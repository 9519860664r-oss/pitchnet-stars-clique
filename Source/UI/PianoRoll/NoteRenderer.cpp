#include "NoteRenderer.h"
#include "PitchToolController.h"
#include "PitchToolHandles.h"
#include "BoxSelector.h"
#include "PitchEditor.h"
#include "States/SelectHandler.h"
#include "States/SplitHandler.h"
#include "VisualWaveformEnvelope.h"
#include "../Components/AppFont.h"
#include "../../Utils/Constants.h"
#include "../../Utils/NoteGainCurve.h"
#include "../../Utils/NoteTimeMap.h"
#include "../../Utils/SibilantDetector.h"
#include "../../Utils/UI/ViewPrefs.h"
#include "../../Utils/ScaleUtils.h"
#include "../../Utils/UI/Theme.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace
{
struct NoteGradientColours
{
  juce::Colour centre;
  juce::Colour side;
};

float getPitchCenterAmount(float midi, int pitchReferenceHz)
{
  const float pitchCenter =
      ScaleUtils::snapMidiToSemitone(midi, pitchReferenceHz);
  const float distanceFromCenter = std::abs(midi - pitchCenter);

  return juce::jlimit(0.0f, 1.0f, distanceFromCenter / 0.5f);
}

juce::Colour interpolateLayeredColour(juce::Colour first,
                                      juce::Colour second,
                                      juce::Colour third,
                                      juce::Colour fourth,
                                      float amount)
{
  if (amount < 1.0f / 3.0f)
    return first.interpolatedWith(second, amount * 3.0f);

  if (amount < 2.0f / 3.0f)
    return second.interpolatedWith(third, amount * 3.0f - 1.0f);

  return third.interpolatedWith(fourth, amount * 3.0f - 2.0f);
}

NoteGradientColours getNoteGradientColoursForAmount(float amount);

NoteGradientColours getNoteGradientColours(float midi, int pitchReferenceHz)
{
  return getNoteGradientColoursForAmount(getPitchCenterAmount(midi, pitchReferenceHz));
}

// With a key: blue exactly on a note of the key, through violet and pink to
// red half a semitone or more away from it (a note outside the key is red).
NoteGradientColours getNoteGradientColoursInKey(float midi, const ScaleUtils::Key &key,
                                                int pitchReferenceHz)
{
  return getNoteGradientColoursForAmount(ScaleUtils::keyMissAmount(midi, key, pitchReferenceHz));
}

NoteGradientColours getNoteGradientColoursForAmount(float amount)
{
  static const juce::Colour inTuneCentre(0xFF1983E0u);
  static const juce::Colour inTuneSide(0xFF0021E2u);
  static const juce::Colour firstLayerCentre(0xFFD66CFFu);
  static const juce::Colour firstLayerSide(0xFF971CFFu);
  static const juce::Colour secondLayerCentre(0xFFFF90EDu);
  static const juce::Colour secondLayerSide(0xFFF624B7u);
  static const juce::Colour outOfTuneCentre(0xFFF95D5Du);
  static const juce::Colour outOfTuneSide(0xFFFF0000u);

  return {
      interpolateLayeredColour(inTuneCentre, firstLayerCentre,
                               secondLayerCentre, outOfTuneCentre, amount),
      interpolateLayeredColour(inTuneSide, firstLayerSide, secondLayerSide,
                               outOfTuneSide, amount)};
}

void setNoteGradientFill(juce::Graphics &g,
                         const juce::Rectangle<float> &bounds,
                         float centreY,
                         const NoteGradientColours &colours)
{
  const float height = bounds.getHeight();
  if (height <= 0.0f || !std::isfinite(height))
  {
    g.setColour(colours.centre);
    return;
  }

  const float top = bounds.getY();
  const float bottom = bounds.getBottom();
  const float gradientCentre =
      juce::jlimit(0.0f, 1.0f, (centreY - top) / height);

  juce::ColourGradient gradient(colours.side, bounds.getCentreX(), top,
                                colours.side, bounds.getCentreX(), bottom,
                                false);
  gradient.addColour(gradientCentre, colours.centre);
  g.setGradientFill(gradient);
}

// A note's waveform outline around its centre line, starting at x = 0:
// the envelope above and mirrored below, smoothed by Catmull-Rom where the
// points are far enough apart for it to show.
juce::Path buildWaveformOutline(const std::vector<float> &values, float width,
                                float waveHeight)
{
  auto catmullRom = [](float t, float p0, float p1, float p2, float p3)
  {
    const float t2 = t * t, t3 = t2 * t;
    return 0.5f * ((2.0f * p1) + (-p0 + p2) * t +
                   (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t2 +
                   (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t3);
  };
  const size_t numPoints = values.size();
  const float spacing = width / static_cast<float>(numPoints - 1);
  // Finer than a pixel the smoothing adds points nobody can see.
  const int curveSegments = spacing >= 3.0f ? 4 : spacing >= 1.5f ? 2 : 1;
  const float half = waveHeight * 0.5f;
  juce::Path path;
  path.preallocateSpace(static_cast<int>(numPoints) * curveSegments * 6 + 16);
  path.startNewSubPath(0.0f, -values[0] * half);
  for (size_t i = 0; i + 1 < numPoints; ++i)
  {
    const float px1 = static_cast<float>(i) * spacing;
    const float v0 = values[i > 0 ? i - 1 : i], v1 = values[i], v2 = values[i + 1],
                v3 = values[i + 2 < numPoints ? i + 2 : i + 1];
    for (int seg = 1; seg <= curveSegments; ++seg)
    {
      const float t = static_cast<float>(seg) / static_cast<float>(curveSegments);
      path.lineTo(px1 + spacing * t, -catmullRom(t, v0, v1, v2, v3) * half);
    }
  }
  path.lineTo(width, values[numPoints - 1] * half);
  for (int i = static_cast<int>(numPoints) - 2; i >= 0; --i)
  {
    const size_t k = static_cast<size_t>(i);
    const float px1 = static_cast<float>(i + 1) * spacing;
    const float v0 = values[k + 2 < numPoints ? k + 2 : k + 1], v1 = values[k + 1],
                v2 = values[k], v3 = values[k > 0 ? k - 1 : k];
    for (int seg = 1; seg <= curveSegments; ++seg)
    {
      const float t = static_cast<float>(seg) / static_cast<float>(curveSegments);
      path.lineTo(px1 - spacing * t, catmullRom(t, v0, v1, v2, v3) * half);
    }
  }
  path.closeSubPath();
  return path;
}

bool isContinuousSplitPair(const Note &left, const Note &right)
{
  return left.getEndFrame() == right.getStartFrame() &&
         left.getSrcEndFrame() == right.getSrcStartFrame();
}
} // namespace

void NoteRenderer::draw(juce::Graphics &g, Pass pass, bool splitModeActive,
                        int componentWidth)
{
  if (!project || !coordMapper)
    return;
  // Notes that came in some other way (a restored or pasted project) find
  // their sibilants before they are drawn; cheap once they have them.
  if (pass == Pass::Body)
    SibilantDetector::ensure(*project);

  const bool drawBodies = pass == Pass::Body || pass == Pass::HoveredBody;
  const bool drawOverlays = pass == Pass::Overlay;
  const bool drawHoverShadow = pass == Pass::HoverShadow;
  const bool drawHoveredBody = pass == Pass::HoveredBody;

  if ((drawHoverShadow || drawHoveredBody) && hoveredNote == nullptr)
    return;

  const float pixelsPerSecond = coordMapper->getPixelsPerSecond();
  const float pixelsPerSemitone = coordMapper->getPixelsPerSemitone();
  const double scrollX = coordMapper->getScrollX();
  const int pitchReferenceHz = project->getPitchReferenceHz();

  const bool isMultiDragging = pitchEditor && pitchEditor->isDraggingMultiNotes();
  const bool isSingleDragging =
      selectHandler && selectHandler->isSingleNoteDragging();
  const bool isDraggingNote = isSingleDragging || isMultiDragging;
  if (drawHoverShadow && isDraggingNote)
    return;

  const std::vector<Note *> *draggedNotes =
      isMultiDragging ? &pitchEditor->getDraggedNotes() : nullptr;
  Note *hoveredMultiDragNote =
      isMultiDragging ? pitchEditor->getHoveredMultiDragNote() : nullptr;
  const auto &audioData = project->getAudioData();
  const auto getSplitHoverLimits = [&](const Note &note)
  {
    int leftLimit = std::numeric_limits<int>::min();
    int rightLimit = std::numeric_limits<int>::max();
    if (!splitModeActive)
      return std::pair {leftLimit, rightLimit};

    std::vector<const Note *> timelineNotes;
    for (const auto &candidate : project->getNotes())
      if (!candidate.isRest())
        timelineNotes.push_back(&candidate);
    std::sort(timelineNotes.begin(), timelineNotes.end(),
              [](const Note *left, const Note *right)
              { return left->getStartFrame() < right->getStartFrame(); });

    const auto &chunkRanges = audioData.segmentChunkRanges;
    const auto getRegionIndex = [&chunkRanges](const Note &candidate)
    {
      if (chunkRanges.empty())
        return 0;
      const int midpoint = candidate.getSrcStartFrame() +
                           std::max(0, candidate.getSrcDurationFrames()) / 2;
      for (size_t i = 0; i < chunkRanges.size(); ++i)
        if (midpoint >= chunkRanges[i].first && midpoint < chunkRanges[i].second)
          return static_cast<int>(i);
      return -1;
    };

    const auto it = std::find(timelineNotes.begin(), timelineNotes.end(), &note);
    if (it == timelineNotes.end())
      return std::pair {leftLimit, rightLimit};

    const auto index = static_cast<size_t>(std::distance(timelineNotes.begin(), it));
    const int noteRegion = getRegionIndex(note);
    if (index > 0 && noteRegion >= 0 &&
        getRegionIndex(*timelineNotes[index - 1]) == noteRegion &&
        isContinuousSplitPair(*timelineNotes[index - 1], note))
    {
      leftLimit = static_cast<int>(std::lround(
          0.5f * framesToSeconds(timelineNotes[index - 1]->getEndFrame() +
                                  note.getStartFrame()) * pixelsPerSecond)) + 2;
    }
    if (index + 1 < timelineNotes.size() && noteRegion >= 0 &&
        getRegionIndex(*timelineNotes[index + 1]) == noteRegion &&
        isContinuousSplitPair(note, *timelineNotes[index + 1]))
    {
      rightLimit = static_cast<int>(std::lround(
          0.5f * framesToSeconds(note.getEndFrame() +
                                  timelineNotes[index + 1]->getStartFrame()) * pixelsPerSecond)) - 2;
    }
    return std::pair {leftLimit, rightLimit};
  };
  const float *globalSamples =
      (drawBodies || drawHoverShadow) && audioData.waveform.getNumSamples() > 0
          ? audioData.waveform.getReadPointer(0)
          : nullptr;
  int globalTotalSamples =
      (drawBodies || drawHoverShadow) ? audioData.waveform.getNumSamples() : 0;

  auto getHighlightedShadowBounds = [&](const Note &note, float x, float y,
                                        float renderedWidth, float noteWidth,
                                        float noteHeight)
  {
    auto shadowVisualBounds =
        juce::Rectangle<float>(x, y, renderedWidth, noteHeight);
    const float *samples = globalSamples;
    int totalSamples = globalTotalSamples;
    int startSample = 0;
    int endSample = 0;
    if (samples && totalSamples > 0)
    {
      const float sampleStartFrame = note.hasTimingPreview()
                                         ? static_cast<float>(note.getSrcStartFrame())
                                         : note.getVisualStartFrame();
      const float sampleEndFrame = note.hasTimingPreview()
                                       ? static_cast<float>(note.getSrcEndFrame())
                                       : note.getVisualEndFrame();
      startSample = static_cast<int>(framesToSeconds(sampleStartFrame) *
                                     audioData.sampleRate);
      endSample = static_cast<int>(framesToSeconds(sampleEndFrame) *
                                   audioData.sampleRate);
      startSample = std::max(0, std::min(startSample, totalSamples - 1));
      endSample = std::max(startSample + 1, std::min(endSample, totalSamples));
    }

    if (samples && totalSamples > 0 && noteWidth > 2.0f &&
        endSample > startSample)
    {
      const int shadowPointCount =
          std::max(2, std::min(512, static_cast<int>(std::ceil(noteWidth)) + 1));
      const auto shadowEnvelope = VisualWaveformEnvelope::build(
          samples, totalSamples, startSample, endSample, shadowPointCount,
          renderedWidth, audioData.sampleRate, pixelsPerSecond, true,
          pitchToolController ? pitchToolController->getAmplitudePreviewGain(note) : 1.0f);
      const float maxSample =
          shadowEnvelope.empty()
              ? 0.0f
              : *std::max_element(shadowEnvelope.begin(), shadowEnvelope.end());

      const float centerY = y + noteHeight * 0.5f;
      const float waveHeight = noteHeight * 3.0f;
      shadowVisualBounds =
          juce::Rectangle<float>(x, centerY - maxSample * waveHeight * 0.5f,
                                 renderedWidth, maxSample * waveHeight);
    }

    return shadowVisualBounds.expanded(4.0f, 4.0f)
        .getSmallestIntegerContainer();
  };

  // Calculate visible time range for culling
  const double visibleStartTime = scrollX / pixelsPerSecond;
  const double visibleEndTime = (scrollX + componentWidth) / pixelsPerSecond;

  // Only notes inside the area being repainted are drawn: a playhead or
  // hover repaint is a thin strip, and building every note's shape for it
  // cost ~12 ms a frame.
  const auto clip = g.getClipBounds();
  // One renderer can draw several tracks in turn (the other tracks' layer),
  // so the shapes are kept across projects; a shape is only reused when its
  // audio and size match, so a recycled note address is harmless.
  if (waveShapes.size() > 6000)
    waveShapes.clear();

  for (auto &note : project->getNotes())
  {
    if (note.isRest())
      continue;
    if ((drawHoveredBody || drawHoverShadow) && &note != hoveredNote)
      continue;

    // Viewport culling: skip notes outside visible area
    const double noteStartTime = framesToSeconds(note.getVisualStartFrame());
    const double noteEndTime = framesToSeconds(note.getVisualEndFrame());
    if (noteEndTime < visibleStartTime || noteStartTime > visibleEndTime)
      continue;

    const float x = static_cast<float>(noteStartTime * pixelsPerSecond);
    const float w = framesToSeconds(note.getVisualDurationFrames()) *
                    pixelsPerSecond;
    const float h = pixelsPerSemitone;
    const float renderedWidth = std::max(w, 4.0f);

    // Position at grid cell center for MIDI note, then offset by pitch adjustment
    const float baseGridCenterY =
        coordMapper->midiToY(note.getMidiNote()) + pixelsPerSemitone * 0.5f;
    const float pitchOffsetPixels = -note.getPitchOffset() * pixelsPerSemitone;
    const float y = baseGridCenterY + pitchOffsetPixels - h * 0.5f;
    // The waveform reaches 1.5 note heights above and below the note.
    if (!drawOverlays &&
        !clip.toFloat().intersects(juce::Rectangle<float>(
            x - 8.0f, y - h * 2.0f - 8.0f, renderedWidth + 16.0f, h * 5.0f + 16.0f)))
      continue;
    const bool isPreviewPlaybackNote =
        previewPlaybackActive && note.getEndFrame() > previewStartFrame &&
        note.getStartFrame() < previewEndFrame;
    if (drawHoveredBody && isPreviewPlaybackNote)
      continue;

    if (drawHoverShadow)
    {
      if (isPreviewPlaybackNote)
        return;

      auto shadowBounds =
          getHighlightedShadowBounds(note, x, y, renderedWidth, w, h);
      const float minimumHoverWidth = PitchToolHandles::minimumHoverWidth;
      if (shadowBounds.getWidth() < minimumHoverWidth)
      {
        const float centerX = x + renderedWidth * 0.5f;
        shadowBounds.setX(static_cast<int>(std::floor(centerX - minimumHoverWidth * 0.5f)));
        shadowBounds.setWidth(static_cast<int>(std::ceil(minimumHoverWidth)));
      }
      const auto [leftLimit, rightLimit] = getSplitHoverLimits(note);
      shadowBounds.setX(std::max(shadowBounds.getX(), leftLimit));
      shadowBounds.setRight(std::min(shadowBounds.getRight(), rightLimit));
      g.setColour(juce::Colours::white.withAlpha(0.08f));
      g.fillRoundedRectangle(shadowBounds.toFloat(), 3.0f);
      return;
    }

    if (drawBodies)
    {
      const NoteGradientColours noteColours =
          greyscale
              ? NoteGradientColours{Skin::colour(0xFFCCCCCCu),
                                    Skin::colour(0xFF3A3A3Au)}
              : [&] {
                  if (keyForNote)
                    if (const auto key = keyForNote(note))
                      return getNoteGradientColoursInKey(note.getAdjustedMidiNote(), *key,
                                                         pitchReferenceHz);
                  return getNoteGradientColours(note.getAdjustedMidiNote(), pitchReferenceHz);
                }();
      juce::Rectangle<float> noteVisualBounds(x, y, renderedWidth, h);
      // The shape that was filled, for the pinned-track outline.
      juce::Path bodyShape;
      // Outline-only pass: fill nothing, but build the same shapes.
      std::optional<juce::Graphics::ScopedSaveState> noFill;
      if (!fillBodies)
      {
        noFill.emplace(g);
        g.reduceClipRegion(juce::Rectangle<int>());
      }
      else if (Skin::starsClique())
      {
        // A soft shadow under the note, as if it floats over the grid.
        g.setColour(juce::Colour(0x1E0A0418u));
        g.fillRoundedRectangle(x + 2.0f, y + h * 0.35f, juce::jmax(2.0f, renderedWidth - 4.0f),
                               h * 0.8f, h * 0.4f);
      }

      // A muted note (Note Off, Delete) keeps only its outline,
      // so it can still be seen, selected and switched back on.
      if (note.getVolumeDb() <= NoteGainCurve::kDeletedNoteDb + 0.5f)
      {
        noFill.reset();
        if (fillBodies)
        {
          juce::Path outline;
          outline.addRoundedRectangle(x, y + 1.0f, renderedWidth, std::max(2.0f, h - 2.0f), 2.0f);
          juce::Path dashed;
          const float dashes[] = {3.0f, 2.0f};
          juce::PathStrokeType(1.2f).createDashedStroke(dashed, outline, dashes, 2);
          g.setColour(noteColours.centre.withAlpha(0.85f));
          g.fillPath(dashed);
          if (note.isSelected())
          {
            g.setColour(juce::Colours::white.withAlpha(0.72f));
            g.drawRoundedRectangle(juce::Rectangle<float>(x, y, renderedWidth, h).expanded(1.0f),
                                   2.0f, 1.5f);
          }
        }
        continue;
      }

      const float *samples = globalSamples;
      int totalSamples = globalTotalSamples;
      int startSample = 0;
      int endSample = 0;
      if (samples && totalSamples > 0)
      {
        const float sampleStartFrame = note.hasTimingPreview()
                                           ? static_cast<float>(note.getSrcStartFrame())
                                           : note.getVisualStartFrame();
        const float sampleEndFrame = note.hasTimingPreview()
                                         ? static_cast<float>(note.getSrcEndFrame())
                                         : note.getVisualEndFrame();
        startSample = static_cast<int>(framesToSeconds(sampleStartFrame) *
                                       audioData.sampleRate);
        endSample = static_cast<int>(framesToSeconds(sampleEndFrame) *
                                     audioData.sampleRate);
        startSample = std::max(0, std::min(startSample, totalSamples - 1));
        endSample = std::max(startSample + 1, std::min(endSample, totalSamples));
      }

      if (samples && totalSamples > 0 && w > 2.0f && endSample > startSample)
      {
        const float centerY = y + h * 0.5f;
        const float waveHeight = h * 3.0f;
        const int pointCount =
            std::max(2, std::min(2048, static_cast<int>(std::ceil(w * 2.0f)) + 1));
        const float gain =
            pitchToolController ? pitchToolController->getAmplitudePreviewGain(note) : 1.0f;
        const float fingerprint = samples[startSample] + 3.0f * samples[(startSample + endSample) / 2] +
                                  7.0f * samples[endSample - 1];
        auto &shape = waveShapes[&note];
        if (shape.fingerprint != fingerprint || shape.samples != samples || shape.totalSamples != totalSamples ||
            shape.startSample != startSample || shape.endSample != endSample ||
            shape.pointCount != pointCount || shape.width != w || shape.height != h ||
            shape.gain != gain || shape.pixelsPerSecond != pixelsPerSecond)
        {
          shape.fingerprint = fingerprint;
          shape.samples = samples;
          shape.totalSamples = totalSamples;
          shape.startSample = startSample;
          shape.endSample = endSample;
          shape.pointCount = pointCount;
          shape.width = w;
          shape.height = h;
          shape.gain = gain;
          shape.pixelsPerSecond = pixelsPerSecond;
          shape.path.clear();
          const auto waveValues = VisualWaveformEnvelope::build(
              samples, totalSamples, startSample, endSample, pointCount, w,
              audioData.sampleRate, pixelsPerSecond, true, gain);
          if (waveValues.size() >= 2)
            shape.path = buildWaveformOutline(waveValues, w, waveHeight);
        }

        if (shape.path.isEmpty())
        {
          if (isPreviewPlaybackNote)
            g.setColour(juce::Colours::white.withAlpha(0.20f));
          else
            setNoteGradientFill(g, noteVisualBounds,
                                noteVisualBounds.getCentreY(), noteColours);

          g.fillRoundedRectangle(x, y, renderedWidth, h, 2.0f);

          if (isPreviewPlaybackNote)
          {
            const float previewProgressX =
                static_cast<float>(previewCurrentTime * pixelsPerSecond);
            const float clipRight =
                juce::jlimit(x, x + renderedWidth, previewProgressX);
            if (clipRight > x)
            {
              juce::Graphics::ScopedSaveState previewClipState(g);
              g.reduceClipRegion(
                  juce::Rectangle<float>(x, y, clipRight - x, h)
                      .getSmallestIntegerContainer());
              setNoteGradientFill(g, noteVisualBounds,
                                  noteVisualBounds.getCentreY(), noteColours);
              g.fillRoundedRectangle(x, y, renderedWidth, h, 2.0f);
            }
          }

          noteVisualBounds = {x, y, renderedWidth, h};
          bodyShape.addRoundedRectangle(x, y, renderedWidth, h, 2.0f);
        }
        else
        {
          // At the note's origin; moved into place where it is drawn.
          juce::Path waveformPath(shape.path);
          waveformPath.applyTransform(juce::AffineTransform::translation(x, centerY));
          noteVisualBounds = waveformPath.getBounds();
          bodyShape = waveformPath;

          if (isPreviewPlaybackNote)
          {
            g.setColour(juce::Colours::white.withAlpha(0.20f));
            g.fillPath(waveformPath);

            const float previewProgressX =
                static_cast<float>(previewCurrentTime * pixelsPerSecond);
            const float clipRight =
                juce::jlimit(x, x + renderedWidth, previewProgressX);
            if (clipRight > x)
            {
              juce::Graphics::ScopedSaveState previewClipState(g);
              const auto clipBounds =
                  juce::Rectangle<float>(x - 2.0f, y - h * 2.0f,
                                         (clipRight - x) + 2.0f, h * 5.0f)
                      .getSmallestIntegerContainer();
              g.reduceClipRegion(clipBounds);
              setNoteGradientFill(g, noteVisualBounds, centerY, noteColours);
              g.fillPath(waveformPath);
            }
          }
          else
          {
            setNoteGradientFill(g, noteVisualBounds, centerY, noteColours);
            g.fillPath(waveformPath);
          }
        }
      }
      else
      {
        if (isPreviewPlaybackNote)
          g.setColour(juce::Colours::white.withAlpha(0.20f));
        else
          setNoteGradientFill(g, noteVisualBounds, noteVisualBounds.getCentreY(),
                              noteColours);

        g.fillRoundedRectangle(x, y, renderedWidth, h, 2.0f);

        if (isPreviewPlaybackNote)
        {
          const float previewProgressX =
              static_cast<float>(previewCurrentTime * pixelsPerSecond);
          const float clipRight =
              juce::jlimit(x, x + renderedWidth, previewProgressX);
          if (clipRight > x)
          {
            juce::Graphics::ScopedSaveState previewClipState(g);
            g.reduceClipRegion(
                juce::Rectangle<float>(x, y, clipRight - x, h)
                    .getSmallestIntegerContainer());
            setNoteGradientFill(g, noteVisualBounds,
                                noteVisualBounds.getCentreY(), noteColours);
            g.fillRoundedRectangle(x, y, renderedWidth, h, 2.0f);
          }
        }

        noteVisualBounds = {x, y, renderedWidth, h};
        bodyShape.addRoundedRectangle(x, y, renderedWidth, h, 2.0f);
      }

      if (drawHoveredBody && !splitModeActive && !bodyShape.isEmpty() && w > 0.0f)
      {
        const auto& edge = note.getEdgePitch();
        const auto tint = [&](float t) {
          return juce::Colour(0xffb58effu).withAlpha(
              0.81f * std::min(1.0f, edge.weight(t, true) + edge.weight(t, false)));
        };
        juce::ColourGradient zones(tint(0), x, y, tint(1), x + w, y, false);
        for (bool left : {true, false})
        {
          const float centre = left ? edge.leftBoundary : edge.rightBoundary;
          const float width = left ? edge.leftFade : edge.rightFade;
          for (int i = -6; i <= 6; ++i)
          {
            const float t = centre + width * static_cast<float>(i) / 12.0f;
            if (t > 0.0f && t < 1.0f) zones.addColour(t, tint(t));
          }
        }
        g.setGradientFill(zones);
        g.fillPath(bodyShape);
      }

      // Sibilants ("Show Sibilants"): the unpitched start / end of
      // the note, hatched. They move with the note but keep their sound.
      if (fillBodies && !noFill.has_value() && !isPreviewPlaybackNote &&
          !bodyShape.isEmpty() && ViewPrefs::showSibilants() &&
          note.hasSibilantInfo() &&
          (note.getSibilantHead() > 0 || note.getSibilantTail() > 0))
      {
        const auto bounds = NoteTimeMap::sibilantBounds(note);
        const float startFrame = note.getVisualStartFrame();
        const float span = std::max(0.001f, note.getVisualEndFrame() - startFrame);
        auto toX = [&](double frame) {
          return x + static_cast<float>((frame - startFrame) / span) * renderedWidth;
        };
        juce::Graphics::ScopedSaveState hatchState(g);
        g.reduceClipRegion(bodyShape);
        g.setColour(noteColours.centre.darker(0.6f).withAlpha(0.85f));
        auto hatch = [&](float left, float right) {
          left = std::max(left, x);
          right = std::min(right, x + renderedWidth);
          for (float lineX = left + 1.0f; lineX < right; lineX += 3.0f)
            g.fillRect(lineX, y - h * 2.0f, 1.0f, h * 5.0f);
        };
        hatch(x, toX(bounds.headEnd));
        hatch(toX(bounds.tailStart), x + renderedWidth);
      }

      noFill.reset();
      if (outlineColour.has_value() && !bodyShape.isEmpty())
      {
        g.setColour(*outlineColour);
        g.strokePath(bodyShape, juce::PathStrokeType(1.0f));
      }

      if (note.isSelected())
      {
        const auto outlineBounds = noteVisualBounds.expanded(1.0f);
        g.setColour(juce::Colours::white.withAlpha(0.72f));
        g.drawRoundedRectangle(outlineBounds, 2.0f, 1.5f);
      }
    }

    const bool isSingleDragged =
        isSingleDragging && selectHandler->getDraggedNote() == &note;
    const bool isMultiDragged =
        isMultiDragging && draggedNotes &&
        std::find(draggedNotes->begin(), draggedNotes->end(), &note) !=
            draggedNotes->end();
    const bool shouldShowPitchTip =
        isSingleDragged || (isMultiDragged && hoveredMultiDragNote == &note);
    const bool isVibratoDragged =
        pitchToolController && pitchToolController->isDraggingVibrato() &&
        pitchToolController->getActiveHandleNote() == &note;
    const bool isTiltDragged =
        pitchToolController && pitchToolController->isDraggingTilt() &&
        pitchToolController->getActiveHandleNote() == &note;
    const bool isDriftDragged = pitchToolController && pitchToolController->isDragging() &&
        pitchToolController->getActiveHandleType() == PitchToolHandles::HandleType::PitchDrift &&
        pitchToolController->getActiveHandleNote() == &note;
    const bool isFormantDragged = pitchToolController && pitchToolController->isDragging() &&
        pitchToolController->getActiveHandleType() == PitchToolHandles::HandleType::Formant &&
        pitchToolController->getActiveHandleNote() == &note;
    const bool isAmplitudeDragged = pitchToolController && pitchToolController->isDragging() &&
        pitchToolController->getActiveHandleType() == PitchToolHandles::HandleType::Amplitude &&
        pitchToolController->getActiveHandleNote() == &note;
    if (drawOverlays && (shouldShowPitchTip || isVibratoDragged || isTiltDragged || isFormantDragged || isDriftDragged || isAmplitudeDragged))
    {
      juce::String label;
      if (isAmplitudeDragged)
      {
        const juce::String prefix = note.getVolumeDb() > 0.0f ? "+" : "";
        const float rms = note.getSourceAmplitude();
        const juce::String level = rms > 0.0f
            ? juce::String(20.0f * std::log10(rms) + note.getVolumeDb(), 1)
            : juce::String::fromUTF8("−∞");
        label = level + " dB (" + prefix +
                juce::String(note.getVolumeDb(), 1) + " dB)";
      }
      else if (isDriftDragged)
      {
        label = juce::String(std::round(note.getPitchDrift() * 100.0f)) + " %";
      }
      else if (isFormantDragged)
      {
        label = juce::String(note.getFormantShift(), 1) + " st";
      }
      else if (isVibratoDragged)
      {
        label = juce::String(std::round(note.getVibrato() * 100.0f)) + " %";
      }
      else if (isTiltDragged)
      {
        label = PitchToolHandles::valueFor(pitchToolController->getActiveHandleType(), note);
      }
      else
      {
        const float deltaSemitones =
            note.getAdjustedMidiNote() - note.getOriginalMidiNote();
        const juce::String prefix = deltaSemitones > 0.0f ? "+" : "";
        label = prefix + juce::String(deltaSemitones, 1) + " st";
      }

      // A control's drag shows its name before the value, where pointing at
      // its button showed it; a pitch drag shows the change just over the note.
      const auto shadowBounds =
          getHighlightedShadowBounds(note, x, y, renderedWidth, w, h).toFloat();
      const juce::String caption = shouldShowPitchTip
          ? juce::String()
          : PitchToolHandles::captionFor(pitchToolController->getActiveHandleType());
      PitchToolHandles::drawTip(
          g, caption, label, x + renderedWidth * 0.5f,
          shouldShowPitchTip ? shadowBounds.getY() - PitchToolHandles::tipHeight + 5.0f
                             : PitchToolHandles::tipTop(shadowBounds.getY()));
    }

    if (drawOverlays && showNoteFramesDebug && &note == hoveredNote)
    {
      const Note *nextNote = nullptr;
      for (const auto &candidate : project->getNotes())
      {
        if (candidate.isRest() || &candidate == &note ||
            candidate.getStartFrame() <= note.getStartFrame())
          continue;
        if (nextNote == nullptr ||
            candidate.getStartFrame() < nextNote->getStartFrame())
          nextNote = &candidate;
      }

      juce::String label =
          "begin " + juce::String(note.getStartFrame()) +
          "   end " + juce::String(note.getEndFrame()) +
          "   length " + juce::String(note.getDurationFrames());
      if (nextNote != nullptr)
      {
        const int gapFrames =
            nextNote->getStartFrame() - note.getEndFrame();
        label += "   next begin " + juce::String(nextNote->getStartFrame()) +
                 "   gap " + juce::String(gapFrames);
      }
      else
      {
        label += "   next begin —";
      }

      constexpr float preferredLabelWidth = 350.0f;
      constexpr float labelHeight = 22.0f;
      const float viewportLeft = static_cast<float>(scrollX) + 4.0f;
      const float viewportRight =
          static_cast<float>(scrollX) + static_cast<float>(componentWidth) -
          4.0f;
      const float labelWidth =
          std::min(preferredLabelWidth, viewportRight - viewportLeft);
      const float preferredX =
          x + renderedWidth * 0.5f - labelWidth * 0.5f;
      const float labelX =
          juce::jlimit(viewportLeft, viewportRight - labelWidth, preferredX);

      const auto hoverBounds =
          getHighlightedShadowBounds(note, x, y, renderedWidth, w, h).toFloat();
      const float viewportTop =
          static_cast<float>(coordMapper->getScrollY()) + 4.0f;
      float labelY = hoverBounds.getY() - labelHeight - 3.0f;
      if (labelY < viewportTop)
        labelY = hoverBounds.getBottom() + 3.0f;

      g.setColour(juce::Colour(0xE6282828u));
      g.fillRoundedRectangle(labelX, labelY, labelWidth, labelHeight, 4.0f);
      g.setColour(Skin::colour(0xFFF2F2F2u));
      g.setFont(AppFont::getFont(11.0f));
      g.drawFittedText(label, static_cast<int>(labelX),
                       static_cast<int>(labelY),
                       static_cast<int>(labelWidth),
                       static_cast<int>(labelHeight),
                       juce::Justification::centred, 1);
    }
  }

  // In split mode, show boundaries only for true contiguous splits. A gap in
  // either timeline or source frames starts a separate logical region, even
  // when GAME placed both notes in the same analysis chunk.
  if (drawOverlays && splitModeActive)
  {
    std::vector<const Note *> timelineNotes;
    timelineNotes.reserve(project->getNotes().size());
    for (const auto &note : project->getNotes())
    {
      if (!note.isRest())
        timelineNotes.push_back(&note);
    }
    std::sort(timelineNotes.begin(), timelineNotes.end(),
              [](const Note *left, const Note *right)
              {
                return left->getStartFrame() < right->getStartFrame();
              });

    const auto &chunkRanges = audioData.segmentChunkRanges;
    auto getRegionIndex = [&chunkRanges](const Note &note)
    {
      if (chunkRanges.empty())
        return 0;

      const int midpoint = note.getSrcStartFrame() +
                           std::max(0, note.getSrcDurationFrames()) / 2;
      for (size_t i = 0; i < chunkRanges.size(); ++i)
      {
        if (midpoint >= chunkRanges[i].first && midpoint < chunkRanges[i].second)
          return static_cast<int>(i);
      }
      return -1;
    };

    g.setColour(Skin::colour(0xFF9A9A9Au)); // Pitch-grid note-name colour
    for (size_t i = 0; i + 1 < timelineNotes.size(); ++i)
    {
      const auto &left = *timelineNotes[i];
      const auto &right = *timelineNotes[i + 1];
      const int leftRegion = getRegionIndex(left);
      if (leftRegion < 0 || leftRegion != getRegionIndex(right) ||
          !isContinuousSplitPair(left, right))
        continue;

      const float boundaryX =
          0.5f * framesToSeconds(left.getEndFrame() + right.getStartFrame()) *
          pixelsPerSecond;
      if (boundaryX < static_cast<float>(scrollX) ||
          boundaryX > static_cast<float>(scrollX + componentWidth))
        continue;

      const float leftY = coordMapper->midiToY(left.getAdjustedMidiNote());
      const float rightY = coordMapper->midiToY(right.getAdjustedMidiNote());
      const float lineTop = std::min(leftY, rightY);
      const float lineBottom = std::max(leftY, rightY) + pixelsPerSemitone;

      const bool hoveringMergeBoundary = splitHandler &&
          splitHandler->isMergeBoundary(&left, &right);
      if (hoveringMergeBoundary)
      {
        const int boundaryPixel = static_cast<int>(std::lround(boundaryX));
        int firstHighlightLeft = std::numeric_limits<int>::min();
        int secondHighlightRight = std::numeric_limits<int>::max();
        if (i > 0 && getRegionIndex(*timelineNotes[i - 1]) == leftRegion &&
            isContinuousSplitPair(*timelineNotes[i - 1], left))
        {
          firstHighlightLeft = static_cast<int>(std::lround(
              0.5f * framesToSeconds(timelineNotes[i - 1]->getEndFrame() +
                                      left.getStartFrame()) * pixelsPerSecond)) + 2;
        }
        if (i + 2 < timelineNotes.size() &&
            getRegionIndex(*timelineNotes[i + 2]) == leftRegion &&
            isContinuousSplitPair(right, *timelineNotes[i + 2]))
        {
          secondHighlightRight = static_cast<int>(std::lround(
              0.5f * framesToSeconds(right.getEndFrame() +
                                      timelineNotes[i + 2]->getStartFrame()) * pixelsPerSecond)) - 2;
        }

        const auto highlightNote = [&](const Note &note, float noteY,
                                       int leftLimit, int rightLimit)
        {
          const float noteX = framesToSeconds(note.getStartFrame()) * pixelsPerSecond;
          const float noteWidth = framesToSeconds(note.getDurationFrames()) * pixelsPerSecond;
          const float renderedWidth = std::max(noteWidth, 4.0f);
          auto shadowBounds = getHighlightedShadowBounds(
              note, noteX, noteY, renderedWidth, noteWidth, pixelsPerSemitone);
          shadowBounds.setX(std::max(shadowBounds.getX(), leftLimit));
          shadowBounds.setRight(std::min(shadowBounds.getRight(), rightLimit));
          g.setColour(juce::Colours::white.withAlpha(0.08f));
          g.fillRoundedRectangle(shadowBounds.toFloat(), 3.0f);
        };

        highlightNote(left, leftY, firstHighlightLeft, boundaryPixel);
        highlightNote(right, rightY, boundaryPixel, secondHighlightRight);

        const auto drawAdjacentBoundary = [&](const Note &first, const Note &second)
        {
          const float adjacentBoundaryX = 0.5f * framesToSeconds(
              first.getEndFrame() + second.getStartFrame()) * pixelsPerSecond;
          const float firstY = coordMapper->midiToY(first.getAdjustedMidiNote());
          const float secondY = coordMapper->midiToY(second.getAdjustedMidiNote());
          g.setColour(Skin::colour(0xFF9A9A9Au));
          g.drawLine(adjacentBoundaryX, std::min(firstY, secondY),
                     adjacentBoundaryX,
                     std::max(firstY, secondY) + pixelsPerSemitone, 1.5f);
        };
        if (i > 0 && getRegionIndex(*timelineNotes[i - 1]) == leftRegion &&
            isContinuousSplitPair(*timelineNotes[i - 1], left))
          drawAdjacentBoundary(*timelineNotes[i - 1], left);
        if (i + 2 < timelineNotes.size() &&
            getRegionIndex(*timelineNotes[i + 2]) == leftRegion &&
            isContinuousSplitPair(right, *timelineNotes[i + 2]))
          drawAdjacentBoundary(right, *timelineNotes[i + 2]);
        continue;
      }

      g.drawLine(boundaryX, lineTop, boundaryX, lineBottom, 1.5f);
    }
  }

  // Draw split guide line when in split mode and hovering over a note
  if (drawOverlays && splitModeActive && splitHandler &&
      splitHandler->getSplitGuideNote() &&
      splitHandler->getSplitGuideX() >= 0)
  {
    auto *guideNote = splitHandler->getSplitGuideNote();
    const float guideX = splitHandler->getSplitGuideX();
    const int guideFrame = secondsToFrames(guideX / pixelsPerSecond);

    if (guideFrame > guideNote->getStartFrame() &&
        guideFrame < guideNote->getEndFrame())
    {
      const float noteY = coordMapper->midiToY(guideNote->getAdjustedMidiNote());
      const float noteH = pixelsPerSemitone;

      g.setColour(Skin::colour(0xFF9A9A9Au));
      g.drawLine(guideX, noteY, guideX, noteY + noteH, 1.5f);
    }
  }
}
