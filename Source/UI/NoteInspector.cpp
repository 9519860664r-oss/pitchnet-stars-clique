#include "NoteInspector.h"
#include "Components/AppFont.h"

#include "PianoRollComponent.h"
#include "../Utils/Constants.h"
#include "../Utils/NoteGainCurve.h"
#include "../Utils/NoteNameParse.h"
#include "../Utils/ScaleUtils.h"
#include "../Utils/UI/Theme.h"

#include <cmath>

namespace {
// Value shared by all notes, or nothing when they differ.
template <typename Get>
std::optional<float> common(const std::vector<Note*>& notes, Get get, float tolerance)
{
    if (notes.empty())
        return std::nullopt;
    const float first = get(*notes.front());
    for (const auto* note : notes)
        if (std::abs(get(*note) - first) > tolerance)
            return std::nullopt;
    return first;
}

bool isMuted(const Note& note) { return note.getVolumeDb() <= NoteGainCurve::kDeletedNoteDb + 0.5f; }

std::vector<Note*> liveSelection(const PianoRollComponent& pianoRoll)
{
    std::vector<Note*> notes;
    for (auto* note : pianoRoll.getSelectedNotes())
        if (note != nullptr && !note->isRest())
            notes.push_back(note);
    return notes;
}
} // namespace

NoteInspector::NoteInspector(PianoRollComponent& owner) : pianoRoll(owner)
{
    using P = PianoRollComponent::NoteProperty;
    setupField(pitch, "Pitch", "", [this](const juce::String& text) {
        pianoRoll.setSelectedNotesProperty(P::Pitch, [text, offset = referenceOffset()](const Note& n) {
            const float current = n.getMidiNote() + n.getPitchOffset() - offset;
            return NoteNameParse::parse(text, current).value_or(current) + offset;
        });
    });
    const auto percent = [this](P property) {
        return [this, property](const juce::String& text) {
            if (auto v = NoteNameParse::parseAmount(text.upToFirstOccurrenceOf("%", false, false)))
                pianoRoll.setSelectedNotesProperty(property, [v](const Note&) { return *v / 100.0f; });
        };
    };
    setupField(modulation, "Modulation", " %", percent(P::Modulation));
    setupField(drift, "Drift", " %", percent(P::Drift));
    setupField(formant, "Formant", " st", [this](const juce::String& text) {
        if (auto v = NoteNameParse::parseAmount(text.upToFirstOccurrenceOf("st", false, true)))
            pianoRoll.setSelectedNotesProperty(P::Formant, [v](const Note&) { return *v; });
    });
    setupField(amplitude, "Amplitude", " dB", [this](const juce::String& text) {
        const auto number = text.upToFirstOccurrenceOf("db", false, true);
        if (auto v = NoteNameParse::parseAmount(number))
            pianoRoll.setSelectedNotesProperty(P::Amplitude, [v](const Note&) {
                return juce::jlimit(-60.0f, 24.0f, *v);
            });
    });

    setupField(slopeLeft, "Slope L", " %", percent(P::SlopeLeft));
    setupField(slopeRight, "Slope R", " %", percent(P::SlopeRight));
    modulation.defaultText = drift.defaultText = slopeLeft.defaultText = slopeRight.defaultText = "100";
    formant.defaultText = amplitude.defaultText = "0";
    for (auto* field : fields())
        if (field->defaultText.isNotEmpty())
        {
            field->caption.addMouseListener(this, false);
            field->caption.setTooltip("Double-click to reset");
        }

    hz.setJustificationType(juce::Justification::centredLeft);
    hz.setColour(juce::Label::textColourId, APP_COLOR_TEXT_MUTED);
    addAndMakeVisible(hz);

    noteOff.setButtonText("Note Off");
    noteOff.setClickingTogglesState(false);
    noteOff.setTooltip("Mute the selected notes (Note Off); click again to bring them back");
    noteOff.onClick = [this] {
        const auto notes = liveSelection(pianoRoll);
        bool allMuted = !notes.empty();
        for (const auto* n : notes)
            allMuted = allMuted && isMuted(*n);
        pianoRoll.setSelectedNotesProperty(P::Amplitude, [allMuted](const Note& n) {
            return allMuted ? n.getUnmutedVolumeDb() : NoteGainCurve::kDeletedNoteDb;
        });
        lastSignature = "<none>";
        refresh();
    };
    addAndMakeVisible(noteOff);

    lookAndFeelChanged();
}

void NoteInspector::setupField(Field& field, const juce::String& caption,
                               const juce::String& suffix,
                               std::function<void(const juce::String&)> onCommit)
{
    field.suffix = suffix;
    field.commit = onCommit;
    field.caption.setText(caption, juce::dontSendNotification);
    field.caption.setColour(juce::Label::textColourId, APP_COLOR_TEXT_MUTED);
    field.caption.setJustificationType(juce::Justification::centredRight);
    addAndMakeVisible(field.caption);

    auto& editor = field.editor;
    editor.setJustification(juce::Justification::centredLeft);
    editor.setSelectAllWhenFocused(true);
    editor.setColour(juce::TextEditor::backgroundColourId, juce::Colours::black.withAlpha(0.25f));
    editor.setColour(juce::TextEditor::outlineColourId, juce::Colours::white.withAlpha(0.08f));
    editor.setColour(juce::TextEditor::textColourId, APP_COLOR_TEXT_PRIMARY);
    editor.setIndents(4, 3);
    auto commit = [this, &editor, onCommit] {
        onCommit(editor.getText());
        editor.giveAwayKeyboardFocus();
        lastSignature = "<none>";
        refresh();
    };
    editor.onReturnKey = commit;
    editor.onEscapeKey = [this, &editor] {
        editor.giveAwayKeyboardFocus();
        lastSignature = "<none>";
        refresh();
    };
    editor.onFocusLost = [this] {
        lastSignature = "<none>";
        refresh();
    };
    addAndMakeVisible(editor);
}

void NoteInspector::showValue(Field& field, std::optional<float> value, int decimals)
{
    if (field.editor.hasKeyboardFocus(true))
        return; // never overwrite what the user is typing
    field.editor.setText(value ? (decimals > 0 ? juce::String(*value, decimals) : juce::String(juce::roundToInt(*value))) + field.suffix
                               : juce::String(juce::CharPointer_UTF8("\xe2\x80\x93")),
                         false);
}

float NoteInspector::referenceOffset() const
{
    // Names follow the project's A4, as the grid does.
    const auto* project = pianoRoll.getProject();
    return project ? ScaleUtils::getReferenceOffsetSemitones(project->getPitchReferenceHz()) : 0.0f;
}

juce::String NoteInspector::selectionSignature() const
{
    juce::String signature(referenceOffset());
    for (const auto* n : liveSelection(pianoRoll))
        signature << juce::String::toHexString(static_cast<juce::int64>(
                         reinterpret_cast<std::uintptr_t>(n)))
                  << ':' << n->getMidiNote() + n->getPitchOffset() << ':' << n->getVibrato()
                  << ':' << n->getPitchDrift() << ':' << n->getFormantShift() << ':'
                  << n->getVolumeDb() << ':' << n->getEdgePitch().leftScale << ':' << n->getEdgePitch().rightScale
                  << ';';
    return signature;
}

void NoteInspector::refresh()
{
    const auto signature = selectionSignature();
    if (signature == lastSignature)
        return;
    lastSignature = signature;

    const auto notes = liveSelection(pianoRoll);
    const bool any = !notes.empty();
    // The fields stay in place and show "-" with nothing selected.
    for (auto* field : fields())
        field->editor.setEnabled(any);
    noteOff.setEnabled(any);
    noteOff.setVisible(any);
    repaint();
    if (!any)
    {
        const juce::String dash(juce::CharPointer_UTF8("\xe2\x80\x93"));
        for (auto* field : fields())
            field->editor.setText(dash, false);
        hz.setText({}, juce::dontSendNotification);
        noteOff.muted = false;
        noteOff.repaint();
        return;
    }

    const auto midi = common(notes, [](const Note& n) { return n.getMidiNote() + n.getPitchOffset(); }, 0.005f);
    if (!pitch.editor.hasKeyboardFocus(true))
        pitch.editor.setText(midi ? NoteNameParse::nameFor(*midi - referenceOffset())
                                  : juce::String(juce::CharPointer_UTF8("\xe2\x80\x93")),
                             false);
    hz.setText(midi ? juce::String(440.0 * std::pow(2.0, (*midi - 69.0) / 12.0), 1) + " Hz"
                    : juce::String(),
               juce::dontSendNotification);
    showValue(modulation, common(notes, [](const Note& n) { return n.getVibrato() * 100.0f; }, 0.05f), 0);
    showValue(drift, common(notes, [](const Note& n) { return n.getPitchDrift() * 100.0f; }, 0.05f), 0);
    showValue(formant, common(notes, [](const Note& n) { return n.getFormantShift(); }, 0.005f), 1);
    showValue(slopeLeft, common(notes, [](const Note& n) { return n.getEdgePitch().leftScale * 100.0f; }, 0.05f), 0);
    showValue(slopeRight, common(notes, [](const Note& n) { return n.getEdgePitch().rightScale * 100.0f; }, 0.05f), 0);

    bool allMuted = true;
    for (const auto* n : notes)
        allMuted = allMuted && isMuted(*n);
    if (allMuted)
    {
        if (!amplitude.editor.hasKeyboardFocus(true))
            amplitude.editor.setText("Off", false);
    }
    else
        showValue(amplitude, common(notes, [](const Note& n) { return n.getVolumeDb(); }, 0.05f), 1);
    noteOff.muted = allMuted;
    noteOff.repaint();
    noteOff.setColour(juce::TextButton::buttonColourId,
                      allMuted ? juce::Colours::white.withAlpha(0.28f)
                               : juce::Colours::black.withAlpha(0.25f));
}

void NoteInspector::lookAndFeelChanged()
{
    for (auto* field : fields())
    {
        field->caption.setColour(juce::Label::textColourId,
                                 juce::Colour(0xFFB9A6DCu));
        field->editor.setColour(juce::TextEditor::backgroundColourId,
                                juce::Colours::black.withAlpha(0.0f));
        field->editor.setColour(juce::TextEditor::outlineColourId,
                                juce::Colours::white.withAlpha(0.0f));
        field->editor.applyColourToAllText(APP_COLOR_TEXT_PRIMARY);
        field->caption.setFont(AppFont::getFont(12.5f));
        field->editor.setFont(AppFont::getFont(12.5f).boldened());
        field->editor.setIndents(8, 3);
    }
    hz.setFont(AppFont::getFont(12.5f));
    noteOff.setButtonText(juce::String());
    hz.setColour(juce::Label::textColourId, juce::Colour(0xFFA895C8u));
    lastSignature = "<none>";
    refresh();
    resized();
    repaint();
}

void NoteInspector::mouseDoubleClick(const juce::MouseEvent& e)
{
    // On a field's name: back to the default, for every selected note.
    for (auto* field : fields())
        if (e.eventComponent == &field->caption && field->defaultText.isNotEmpty() &&
            field->editor.isEnabled() && field->commit)
        {
            field->commit(field->defaultText);
            lastSignature = "<none>";
            refresh();
        }
}

void NoteInspector::paint(juce::Graphics& g)
{
    Skin::paintZone(g, getLocalBounds());
    // Dark wells to type into, fainter while no note is selected.
    g.setColour(juce::Colour(0xFF0D0719u).withAlpha(noteOff.isEnabled() ? 0.55f : 0.28f));
    for (auto* field : fields())
        g.fillRoundedRectangle(field->editor.getBounds().toFloat(), 9.0f);
}

void NoteInspector::resized()
{
    // Design: 18 px in, 14 px between groups, 28 px fields, 36 px Note Off.
    auto area = getLocalBounds().withTrimmedLeft(18).withTrimmedRight(6);
    noteOff.setBounds(area.removeFromRight(36).withSizeKeepingCentre(36, 36));
    const auto font = AppFont::getFont(12.5f);
    const auto captionW = [&font](Field& f) {
        return juce::GlyphArrangement::getStringWidthInt(font, f.caption.getText()) + 4;
    };
    // Narrow editor: smaller gaps, and the Hz readout goes first.
    int natural = 70 + 84 + 58 * 3 + 62 + 5 * (5 + 14) + 10;
    for (auto* f : {&pitch, &modulation, &drift, &formant, &amplitude})
        natural += captionW(*f);
    const bool tight = natural > area.getWidth();
    const int gap = tight ? 8 : 14;
    const auto place = [&](Field& field, int editorWidth) {
        field.caption.setBounds(area.removeFromLeft(captionW(field)));
        area.removeFromLeft(5);
        field.editor.setBounds(area.removeFromLeft(editorWidth).withSizeKeepingCentre(editorWidth, 28));
        area.removeFromLeft(gap);
    };
    place(pitch, 84);
    hz.setBounds(tight ? juce::Rectangle<int>() : area.removeFromLeft(64));
    if (!tight)
        area.removeFromLeft(6);
    place(modulation, 58);
    place(drift, 58);
    place(formant, 58);
    place(amplitude, 62);
    const int slopesWidth = captionW(slopeLeft) + captionW(slopeRight) + 2 * (5 + 58) + gap;
    if (area.getWidth() >= slopesWidth)
    {
        place(slopeLeft, 58);
        place(slopeRight, 58);
    }
    else
        for (auto* f : {&slopeLeft, &slopeRight})
        {
            f->caption.setBounds({});
            f->editor.setBounds({});
        }
}
