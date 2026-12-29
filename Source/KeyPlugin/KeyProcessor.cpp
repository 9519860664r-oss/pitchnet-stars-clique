#include "KeyProcessor.h"
#include "KeyEditor.h"

KeyProcessor::KeyProcessor()
    : AudioProcessor(BusesProperties()
                         .withInput("Input", juce::AudioChannelSet::stereo(), true)
                         .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      Thread("PitchNet Key")
{
    startThread(juce::Thread::Priority::low);
}

KeyProcessor::~KeyProcessor() { stopThread(10000); }

KeyProcessor::View KeyProcessor::view() const
{
    const juce::ScopedLock guard(lock);
    return current;
}

std::optional<KeyProcessor::Key> KeyProcessor::chosen() const
{
    const juce::ScopedLock guard(lock);
    return pinned;
}

std::optional<KeyProcessor::Key> KeyProcessor::key() const
{
    const juce::ScopedLock guard(lock);
    if (pinned) return pinned;
    if (current.found) return current.keys[0];
    return std::nullopt;
}

void KeyProcessor::choose(std::optional<Key> key)
{
    const juce::ScopedLock guard(lock);
    pinned = key;
}

std::vector<KeyProcessor::Part> KeyProcessor::parts() const
{
    std::vector<Part> result;
    {
        const juce::ScopedLock guard(lock);
        if (!severalKeys || pinned || !current.found || current.parts.size() < 2) return {};
        result = current.parts;
    }
    if (const double bar = barSeconds.load(); bar > 0.5)
        for (size_t i = 1; i < result.size(); ++i)
        {
            const double first = firstBar.load();
            const double snapped = first + std::round((result[i].seconds - first) / bar) * bar;
            if (std::abs(snapped - result[i].seconds) <= 1.5 && snapped > result[i - 1].seconds) result[i].seconds = snapped;
        }
    return result;
}

void KeyProcessor::changedByHand()
{
    updateHostDisplay(juce::AudioProcessorListener::ChangeDetails{}.withNonParameterStateChanged(true));
}

void KeyProcessor::listenAgain()
{
    const juce::ScopedLock guard(lock);
    current = {};
    heldSeconds = 0.0;
    pinned.reset();
    nextFile = juce::File();
    restart = true;
    notify();
}

void KeyProcessor::analyseFile(const juce::File& file)
{
    const juce::ScopedLock guard(lock);
    current = {};
    heldSeconds = 0.0;
    pinned.reset();
    current.file = file.getFileName();
    current.readingFile = true;
    nextFile = file;
    restart = true;
    notify();
}

// ---- Audio -----------------------------------------------------------------

void KeyProcessor::prepareToPlay(double sampleRate, int maximumBlock)
{
    const juce::ScopedLock guard(queueLock);
    const int size = juce::jmax(static_cast<int>(sampleRate * 4.0), maximumBlock * 4);
    queue.assign(static_cast<size_t>(size), 0.0f);
    fifo.setTotalSize(size);
    fifo.reset();
    markFifo.reset();
    written = consumed = 0;
    timeKnown = false;
    inputRate = sampleRate;
}

bool KeyProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const
{
    const auto out = layouts.getMainOutputChannelSet();
    return (out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo()) &&
           layouts.getMainInputChannelSet() == out;
}

void KeyProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    // The audio itself is never changed.
    const int channels = juce::jmin(2, getTotalNumInputChannels(), buffer.getNumChannels());
    const int samples = buffer.getNumSamples();
    if (channels == 0 || samples == 0) return;
    float peak = 0.0f;
    for (int c = 0; c < channels; ++c) peak = juce::jmax(peak, buffer.getMagnitude(c, 0, samples));
    inputLevel = juce::jmax(peak, inputLevel.load() * 0.9f);
    // Silence teaches nothing, and would only stretch the time shown.
    if (peak < 1.0e-4f) return;

    // The size only changes in prepareToPlay, which no host overlaps with
    // this; try-lock so that one that does cannot block the audio.
    const juce::ScopedTryLock guard(queueLock);
    if (!guard.isLocked()) return;

    double seconds = std::numeric_limits<double>::quiet_NaN();
    if (auto* playHead = getPlayHead())
        if (const auto position = playHead->getPosition(); position && position->getIsPlaying())
        {
            if (const auto now = position->getTimeInSeconds()) seconds = *now;
            const auto bpm = position->getBpm(), quarter = position->getPpqPosition(), bar = position->getPpqPositionOfLastBarStart();
            const auto signature = position->getTimeSignature();
            if (std::isfinite(seconds) && bpm && quarter && bar && signature && *bpm > 0.0 && signature->denominator > 0)
            {
                barSeconds = 240.0 / *bpm * signature->numerator / signature->denominator;
                firstBar = seconds - (*quarter - *bar) * 60.0 / *bpm;
            }
        }
    const bool known = std::isfinite(seconds);
    if (known != timeKnown || written == 0 || (known && std::abs(seconds - nextSeconds) > 0.02))
    {
        const auto mark = markFifo.write(1);
        if (mark.blockSize1 == 1) marks[static_cast<size_t>(mark.startIndex1)] = {written, seconds};
    }

    const auto write = fifo.write(samples);
    const float gain = 1.0f / static_cast<float>(channels);
    int source = 0;
    const auto copy = [&](int start, int count) {
        for (int i = 0; i < count; ++i, ++source)
        {
            float sum = 0.0f;
            for (int c = 0; c < channels; ++c) sum += buffer.getReadPointer(c)[source];
            queue[static_cast<size_t>(start + i)] = std::isfinite(sum) ? sum * gain : 0.0f;
        }
    };
    copy(write.startIndex1, write.blockSize1);
    copy(write.startIndex2, write.blockSize2);
    // What did not fit is missing from the sound, but not from the time: the
    // next block will not follow on and gets a mark of its own.
    written += source;
    timeKnown = known;
    nextSeconds = seconds + (getSampleRate() > 0.0 ? source / getSampleRate() : 0.0);
}

// ---- Worker ----------------------------------------------------------------

void KeyProcessor::publish(const KeyDetector::Result& result)
{
    const juce::ScopedLock guard(lock);
    if (restart) return; // the user asked for something else meanwhile
    if (current.found && result.seconds < heldSeconds) return;
    current.seconds = result.seconds;
    if (!result.valid) return;
    heldSeconds = 0.0;
    if (!fromFile)
    {
        current.file.clear();
        current.fileFailed = false;
    }
    current.found = true;
    current.parts.clear();
    for (const auto& part : result.parts)
        current.parts.push_back({part.seconds, part.length, {part.root, part.minor ? KeyModes::kMinor : KeyModes::kMajor}});
    for (size_t i = 0; i < current.keys.size(); ++i)
    {
        current.keys[i] = {result.keys[i].root, result.keys[i].minor ? KeyModes::kMinor : KeyModes::kMajor};
        current.probability[i] = result.keys[i].probability;
    }
    current.referenceHz = result.referenceHz;
    for (size_t n = 0; n < 12; ++n)
    {
        const auto& note = result.notes[n];
        current.cents[n] = note.heard && std::abs(note.cents) >= kOutOfTuneCents ? note.cents : 0.0f;
    }
}

bool KeyProcessor::readFile(const juce::File& file)
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    KeyDetector::Result result;
    if (reader != nullptr && reader->sampleRate > 0.0)
    {
        KeyDetector detector;
        detector.prepare(reader->sampleRate);
        detector.setTime(0.0); // a beat starts where the project starts
        constexpr int kBlock = 8192;
        juce::AudioBuffer<float> block(2, kBlock);
        // Ten minutes say everything there is to say about a beat.
        const auto length = juce::jmin(reader->lengthInSamples, static_cast<juce::int64>(reader->sampleRate * 600.0));
        for (juce::int64 at = 0; at < length && !threadShouldExit() && !restart; at += kBlock)
        {
            const int n = static_cast<int>(juce::jmin<juce::int64>(kBlock, length - at));
            reader->read(&block, 0, n, at, true, true);
            block.addFrom(0, 0, block, 1, 0, n); // mono files fill both
            block.applyGain(0, 0, n, 0.5f);
            detector.push(block.getReadPointer(0), n);
        }
        const auto cancelled = [this] { return threadShouldExit() || restart.load(); };
        if (!cancelled()) result = detector.analyse(cancelled);
    }
    publish(result);
    const juce::ScopedLock guard(lock);
    if (restart) return false;
    current.readingFile = false;
    current.fileFailed = !result.valid;
    return result.valid;
}

void KeyProcessor::run()
{
    KeyDetector detector;
    std::vector<float> block;
    double rate = 0.0, analysedAt = 0.0;
    std::vector<Mark> times;
    const auto cancelled = [this] { return threadShouldExit() || restart.load(); };
    while (!threadShouldExit())
    {
        if (restart.exchange(false))
        {
            juce::File file;
            {
                const juce::ScopedLock guard(lock);
                std::swap(file, nextFile);
            }
            fromFile = file != juce::File();
            detector.reset();
            analysedAt = 0.0;
            // A file that says nothing leaves the ear to the channel.
            if (fromFile && !readFile(file)) fromFile = false;
            continue;
        }
        if (const double now = inputRate.load(); now > 0.0 && now != rate)
        {
            if (rate > 0.0)
            {
                const juce::ScopedLock guard(lock);
                heldSeconds = juce::jmax(heldSeconds, current.seconds);
            }
            rate = now;
            detector.prepare(rate);
            analysedAt = 0.0;
        }
        {
            const juce::ScopedLock guard(queueLock);
            const auto read = fifo.read(fifo.getNumReady());
            block.assign(queue.begin() + read.startIndex1, queue.begin() + read.startIndex1 + read.blockSize1);
            block.insert(block.end(), queue.begin() + read.startIndex2, queue.begin() + read.startIndex2 + read.blockSize2);
            times.clear();
            const auto ready = markFifo.read(markFifo.getNumReady());
            ready.forEach([&](int i) {
                auto mark = marks[static_cast<size_t>(i)];
                mark.at = juce::jlimit<juce::int64>(0, static_cast<juce::int64>(block.size()), mark.at - consumed);
                times.push_back(mark);
            });
            consumed += static_cast<juce::int64>(block.size());
        }
        inputLevel = inputLevel.load() * 0.8f;
        if (!block.empty() && !fromFile)
        {
            int done = 0;
            for (const auto& mark : times)
            {
                const int at = static_cast<int>(mark.at);
                if (at > done) detector.push(block.data() + done, at - done);
                done = juce::jmax(done, at);
                detector.setTime(mark.seconds);
            }
            detector.push(block.data() + done, static_cast<int>(block.size()) - done);
            if (const double heard = detector.secondsHeard(); heard - analysedAt >= 1.0)
            {
                analysedAt = heard;
                publish(detector.analyse(cancelled));
            }
        }
        wait(100);
    }
}

// ---- Sending ---------------------------------------------------------------

KeyLink::Message KeyProcessor::makeMessage(Key key, const View& view, bool tuning, bool notes,
                                           const std::vector<Part>& parts)
{
    KeyLink::Message message;
    message.root = key.root;
    message.mode = key.mode;
    if (!view.found) return message;
    const int hz = juce::roundToInt(view.referenceHz);
    if (tuning) message.referenceHz = hz;
    if (parts.size() > 1)
    {
        message.root = parts.front().key.root;
        message.mode = parts.front().key.mode;
        for (size_t i = 1; i < parts.size() && message.changes.size() < static_cast<size_t>(KeyLink::Message::kMaxChanges); ++i)
            message.changes.push_back({parts[i].seconds, parts[i].key.root, parts[i].key.mode});
        return message; // the tuned notes of one key would be wrong in the next
    }
    if (notes)
    {
        message.notesUsed = KeyModes::notes(key.root, key.mode);
        for (size_t n = 0; n < 12; ++n)
            if ((message.notesUsed >> n & 1) != 0 && view.cents[n] != 0.0f)
            {
                message.hasNoteCents = true;
                message.cents[n] = view.cents[n];
            }
        // PitchNet takes A4 in whole hertz; the notes carry the rest.
        if (message.hasNoteCents && tuning)
            for (size_t n = 0; n < 12; ++n)
                if ((message.notesUsed >> n & 1) != 0)
                    message.cents[n] = juce::jlimit(-50.0f, 50.0f, message.cents[n] +
                                                    static_cast<float>(1200.0 * std::log2(view.referenceHz / hz)));
        if (!message.hasNoteCents) message.notesUsed = 0;
    }
    return message;
}

bool KeyProcessor::send()
{
    const auto now = key();
    if (!now) return false;
    const auto message = makeMessage(*now, view(), sendTuning, sendNotes, parts());
    if (!link.send(message)) return false;
    lastSent = message;
    sentAt = juce::Time::getMillisecondCounter();
    return true;
}

bool KeyProcessor::justSent() const
{
    const auto now = key();
    if (!now || !lastSent || juce::Time::getMillisecondCounter() - sentAt > 3000) return false;
    const auto m = makeMessage(*now, view(), sendTuning, sendNotes, parts());
    bool same = m.root == lastSent->root && m.mode == lastSent->mode && m.referenceHz == lastSent->referenceHz &&
                m.hasNoteCents == lastSent->hasNoteCents && m.changes.size() == lastSent->changes.size();
    for (size_t i = 0; same && i < m.changes.size(); ++i)
        same = m.changes[i].root == lastSent->changes[i].root && m.changes[i].mode == lastSent->changes[i].mode &&
               std::abs(m.changes[i].seconds - lastSent->changes[i].seconds) < 0.05;
    // More listening moves the cents a little; that is not news.
    for (size_t n = 0; n < 12; ++n) same = same && std::abs(m.cents[n] - lastSent->cents[n]) < 3.0f;
    return same;
}

// ---- State -----------------------------------------------------------------

void KeyProcessor::getStateInformation(juce::MemoryBlock& data)
{
    juce::XmlElement xml("PitchNetKey");
    xml.setAttribute("tuning", sendTuning.load());
    xml.setAttribute("notes", sendNotes.load());
    xml.setAttribute("several", severalKeys.load());
    if (const double bar = barSeconds.load(); bar > 0.0)
    {
        xml.setAttribute("bar", bar);
        xml.setAttribute("firstBar", firstBar.load());
    }
    const juce::ScopedLock guard(lock);
    if (pinned)
    {
        xml.setAttribute("root", pinned->root);
        xml.setAttribute("mode", pinned->mode);
    }
    if (current.found)
    {
        auto* heard = xml.createNewChildElement("Heard");
        heard->setAttribute("a4", current.referenceHz);
        heard->setAttribute("file", current.file);
        heard->setAttribute("seconds", current.seconds);
        for (const auto& part : current.parts)
        {
            auto* e = heard->createNewChildElement("Part");
            e->setAttribute("at", part.seconds);
            e->setAttribute("length", part.length);
            e->setAttribute("root", part.key.root);
            e->setAttribute("mode", part.key.mode);
        }
        for (size_t i = 0; i < current.keys.size(); ++i)
        {
            auto* key = heard->createNewChildElement("Key");
            key->setAttribute("root", current.keys[i].root);
            key->setAttribute("mode", current.keys[i].mode);
            key->setAttribute("probability", current.probability[i]);
        }
        for (size_t n = 0; n < 12; ++n)
            if (current.cents[n] != 0.0f)
            {
                auto* note = heard->createNewChildElement("Note");
                note->setAttribute("note", static_cast<int>(n));
                note->setAttribute("cents", current.cents[n]);
            }
    }
    copyXmlToBinary(xml, data);
}

void KeyProcessor::setStateInformation(const void* data, int size)
{
    const auto xml = getXmlFromBinary(data, size);
    if (xml == nullptr || !xml->hasTagName("PitchNetKey")) return;
    const auto readKey = [](const juce::XmlElement& e) {
        Key key{juce::jlimit(0, 11, e.getIntAttribute("root")), e.getIntAttribute("mode")};
        if (KeyModes::find(key.mode) == nullptr) key.mode = KeyModes::kMajor;
        return key;
    };
    sendTuning = xml->getBoolAttribute("tuning", true);
    sendNotes = xml->getBoolAttribute("notes", false);
    severalKeys = xml->getBoolAttribute("several", false);
    if (const double bar = xml->getDoubleAttribute("bar"), first = xml->getDoubleAttribute("firstBar");
        std::isfinite(bar) && std::isfinite(first) && bar > 0.0)
    {
        barSeconds = bar;
        firstBar = first;
    }
    const juce::ScopedLock guard(lock);
    pinned.reset();
    if (xml->hasAttribute("mode")) pinned = readKey(*xml);
    View restored;
    if (const auto* heard = xml->getChildByName("Heard"))
    {
        size_t i = 0;
        for (const auto* e : heard->getChildWithTagNameIterator("Key"))
            if (i < restored.keys.size())
            {
                restored.keys[i] = readKey(*e);
                restored.probability[i++] = static_cast<float>(e->getDoubleAttribute("probability"));
            }
        restored.found = i == restored.keys.size();
        restored.referenceHz = juce::jlimit(400.0, 480.0, heard->getDoubleAttribute("a4", 440.0));
        restored.file = heard->getStringAttribute("file");
        restored.seconds = juce::jlimit(0.0, 1.0e6, heard->getDoubleAttribute("seconds"));
        for (const auto* e : heard->getChildWithTagNameIterator("Part"))
        {
            const double at = e->getDoubleAttribute("at"), length = e->getDoubleAttribute("length");
            if (std::isfinite(at) && std::isfinite(length) && (restored.parts.empty() || at > restored.parts.back().seconds))
                restored.parts.push_back({at, length, readKey(*e)});
        }
        for (const auto* e : heard->getChildWithTagNameIterator("Note"))
            restored.cents[static_cast<size_t>(juce::jlimit(0, 11, e->getIntAttribute("note")))] =
                juce::jlimit(-50.0f, 50.0f, static_cast<float>(e->getDoubleAttribute("cents")));
    }
    current = restored;
    heldSeconds = restored.found ? restored.seconds : 0.0;
    fromFile = restored.found && restored.file.isNotEmpty();
}

juce::AudioProcessorEditor* KeyProcessor::createEditor() { return new KeyEditor(*this); }

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new KeyProcessor(); }
