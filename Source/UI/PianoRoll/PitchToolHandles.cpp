#include "PitchToolHandles.h"
#include "../../Models/Project.h"
#include "../../Utils/NoteGainCurve.h"
#include "../../Utils/UI/Skin.h"
#include "../Components/AppFont.h"
#include "BinaryData.h"

#include <algorithm>
#include <cmath>

namespace {

juce::Image loadIcon(const char* resourceName)
{
  int size = 0;
  const auto* data = BinaryData::getNamedResource(resourceName, size);
  return data ? juce::ImageFileFormat::loadFrom(data, size) : juce::Image();
}

float textWidth(const juce::Font& font, const juce::String& text)
{
  return static_cast<float>(juce::GlyphArrangement::getStringWidthInt(font, text));
}

} // namespace

PitchToolHandles::PitchToolHandles()
    : leftTiltIcon(loadIcon("ltilt_png")),
      vibratoIcon(loadIcon("vibrato_png")),
      driftIcon(loadIcon("drift_png")),
      formantIcon(loadIcon("formant_png")),
      amplitudeIcon(loadIcon("amplitude_png")),
      rightTiltIcon(loadIcon("rtilt_png")) {
  handles.reserve(8);
}

juce::String PitchToolHandles::captionFor(HandleType type) {
  switch (type) {
    case HandleType::Vibrato: return "Modulation";
    case HandleType::PitchDrift: return "Drift";
    case HandleType::Formant: return "Formant";
    case HandleType::Amplitude: return "Amplitude";
    case HandleType::TiltLeft: return "Left Slope";
    case HandleType::TiltRight: return "Right Slope";
    default: return {};
  }
}

juce::String PitchToolHandles::valueFor(HandleType type, const Note& note) {
  const auto signedSemitones = [](float value) {
    return (value > 0.0f ? "+" : "") + juce::String(value, 1) + " st";
  };
  switch (type) {
    case HandleType::Vibrato:
      return juce::String(static_cast<int>(std::round(note.getVibrato() * 100.0f))) + "%";
    case HandleType::PitchDrift:
      return juce::String(static_cast<int>(std::round(note.getPitchDrift() * 100.0f))) + "%";
    case HandleType::Formant:
      return signedSemitones(note.getFormantShift());
    case HandleType::Amplitude:
      return note.getVolumeDb() <= NoteGainCurve::kDeletedNoteDb + 0.5f
                 ? juce::String("Off")
                 : (note.getVolumeDb() > 0.0f ? "+" : "") + juce::String(note.getVolumeDb(), 1) +
                       " dB";
    case HandleType::TiltLeft: return juce::String(std::round(note.getEdgePitch().leftScale * 100.0f)) + "%";
    case HandleType::TiltRight: return juce::String(std::round(note.getEdgePitch().rightScale * 100.0f)) + "%";
    case HandleType::BoundaryLeft:
    case HandleType::BoundaryRight: {
      const auto& edge = note.getEdgePitch();
      const bool left = type == HandleType::BoundaryLeft;
      const float ms = 1000.0f * (note.getEndFrame() - note.getStartFrame()) * HOP_SIZE / SAMPLE_RATE;
      return juce::String(std::round((left ? edge.leftBoundary : 1.0f - edge.rightBoundary) * ms))
          + " ms   Fade " + juce::String(std::round((left ? edge.leftFade : edge.rightFade) * ms)) + " ms";
    }
    default: return {};
  }
}

void PitchToolHandles::drawTip(juce::Graphics& g, const juce::String& caption,
                               const juce::String& value, float centreX, float top) {
  const bool sc = Skin::starsClique();
  const auto captionFont = AppFont::getFont(11.0f);
  const auto valueFont = AppFont::getBoldFont(11.0f);
  const float captionWidth =
      caption.isEmpty() ? 0.0f : textWidth(captionFont, caption) + 5.0f;
  const float valueWidth = textWidth(valueFont, value);
  const float width = std::max(60.0f, captionWidth + valueWidth + 20.0f);
  const juce::Rectangle<float> tip(std::round(centreX - width * 0.5f), std::round(top), width,
                                   tipHeight);
  const float radius = sc ? tipHeight * 0.5f : 4.0f;
  // Solid enough that the text reads over notes and the pitch curve.
  g.setColour(sc ? juce::Colour(0xF21C1130u) : Skin::colour(0xFF2E2E2Du));
  g.fillRoundedRectangle(tip, radius);
  if (sc) {
    g.setColour(Skin::glass(0.24f));
    g.drawRoundedRectangle(tip.reduced(0.5f), radius, 1.0f);
  }
  auto text = tip.withSizeKeepingCentre(captionWidth + valueWidth + 2.0f, tipHeight);
  if (caption.isNotEmpty()) {
    g.setColour(sc ? juce::Colour(0xFFB9A6DCu) : Skin::colour(0xFF9A9A9Au));
    g.setFont(captionFont);
    g.drawText(caption, text.removeFromLeft(captionWidth), juce::Justification::centredLeft,
               false);
  }
  g.setColour(sc ? juce::Colours::white : Skin::colour(0xFFEFEFEFu));
  g.setFont(valueFont);
  g.drawText(value, text, juce::Justification::centredLeft, false);
}

const juce::Image& PitchToolHandles::getIconForType(HandleType type) const {
  switch (type) {
    case HandleType::TiltLeft: return leftTiltIcon;
    case HandleType::PitchDrift: return driftIcon;
    case HandleType::Formant: return formantIcon;
    case HandleType::Amplitude: return amplitudeIcon;
    case HandleType::TiltRight: return rightTiltIcon;
    default: return vibratoIcon;
  }
}

void PitchToolHandles::updateHandles(const std::vector<Note*>& selectedNotes,
                                     const CoordinateMapper& mapper,
                                     const juce::Rectangle<float>& hoverBounds,
                                     juce::Range<float> viewport,
                                     juce::Range<float> verticalViewport,
                                     const Project* pitchSource) {
  handles.clear();
  visibleY = verticalViewport;

  Note* note = nullptr;
  for (auto* candidate : selectedNotes)
    if (candidate) {
      note = candidate;
      break;
    }
  if (!note)
    return;

  // The rendered hover area when the piano roll supplies it; the note's own
  // row otherwise.
  auto area = hoverBounds;
  if (area.isEmpty()) {
    const float left = mapper.timeToX(mapper.framesToSeconds(note->getStartFrame()));
    const float right = mapper.timeToX(mapper.framesToSeconds(note->getEndFrame()));
    area = juce::Rectangle<float>(left, mapper.midiToY(note->getAdjustedMidiNote()),
                                  std::max(right - left, 4.0f), mapper.getPixelsPerSemitone())
               .expanded(4.0f);
  }

  const float x = mapper.timeToX(mapper.framesToSeconds(note->getStartFrame()));
  noteWidth = mapper.timeToX(mapper.framesToSeconds(note->getEndFrame())) - x;
  noteCentreY = area.getCentreY();
  noteBottom = area.getBottom();
  const auto& edge = note->getEdgePitch();
  const float pinY = area.getY() - 3.0f;
  const bool crowded = noteWidth * (edge.rightBoundary - edge.leftBoundary) < 20.0f;
  // Keep the six targets stable as their values change. Only the side
  // carrying a pin needs space for its diamond and the two-sided fade beam.
  const float width = viewport.isEmpty() ? buttonGroupWidth
      : std::clamp(viewport.getLength() - 8.0f, minimumHoverWidth, buttonGroupWidth);
  const float slot = (width - buttonGap * 2.0f) / 3.0f;
  float left = std::round(area.getCentreX() - width * 0.5f);
  if (!viewport.isEmpty())
    left = std::clamp(left, viewport.getStart() + 4.0f,
                      std::max(viewport.getStart() + 4.0f, viewport.getEnd() - width - 4.0f));
  float topY = std::round(area.getY() - rowGap - buttonHeight);
  float bottomY = std::round(area.getBottom() + (crowded ? rowGap : buttonGap));
  // A pitch bend can leave the waveform. Clear the part under these buttons
  // without letting a distant scoop push the controls away from the note.
  if (pitchSource) {
    const auto& audio = pitchSource->getAudioData();
    const int first = std::max({0, note->getStartFrame(),
                                mapper.secondsToFrames(mapper.xToTime(left)) - 1});
    const int end = std::min({note->getEndFrame(), static_cast<int>(audio.basePitch.size()),
                              mapper.secondsToFrames(mapper.xToTime(left + width)) + 2});
    float high = topY + buttonHeight, low = bottomY;
    for (int i = first; i < end; ++i) {
      const float midi = audio.basePitch[i] + pitchSource->getGlobalPitchOffset() +
          (i < static_cast<int>(audio.deltaPitch.size()) ? audio.deltaPitch[i] : 0.0f);
      if (midi <= 0 || !std::isfinite(midi)) continue;
      const float y = mapper.midiToY(midi) + mapper.getPixelsPerSemitone() * 0.5f;
      high = std::min(high, y - buttonGap);
      low = std::max(low, y + buttonGap);
    }
    topY = std::max(topY - buttonHeight, std::floor(high) - buttonHeight);
    bottomY = std::min(bottomY + buttonHeight, std::ceil(low));
  }
  // Near a viewport edge move both rows to the visible side in the same order.
  if (!verticalViewport.isEmpty()) {
    if (topY < verticalViewport.getStart() &&
        bottomY + 2 * buttonHeight + buttonGap <= verticalViewport.getEnd()) {
      topY = bottomY;
      bottomY += buttonHeight + buttonGap;
    } else if (bottomY + buttonHeight > verticalViewport.getEnd() &&
               topY - buttonHeight - buttonGap >= verticalViewport.getStart()) {
      bottomY = topY;
      topY -= buttonHeight + buttonGap;
    }
  }
  const auto add = [&](HandleType type, int column, float y) {
    handles.push_back(
        {type, {left + (slot + buttonGap) * static_cast<float>(column), y, slot, buttonHeight},
         note});
  };
  add(HandleType::TiltLeft, 0, topY);
  add(HandleType::Vibrato, 1, topY);
  add(HandleType::TiltRight, 2, topY);
  add(HandleType::PitchDrift, 0, bottomY);
  add(HandleType::Amplitude, 1, bottomY);
  add(HandleType::Formant, 2, bottomY);

  const auto pin = [&](HandleType type, float position, float y) {
    handles.push_back({type, {x + noteWidth * position - 9.0f, y - 9.0f, 18.0f, 18.0f}, note});
  };
  pin(HandleType::BoundaryLeft, edge.leftBoundary, pinY);
  pin(HandleType::BoundaryRight, edge.rightBoundary, crowded ? area.getBottom() + 3.0f : pinY);
  tipCentreX = left + width * 0.5f;
  tipY = topY - buttonGap - tipHeight;
  if (topY >= area.getBottom() || (!verticalViewport.isEmpty() && tipY < verticalViewport.getStart()))
    tipY = bottomY + buttonHeight + buttonGap;
}

void PitchToolHandles::draw(juce::Graphics& g) const {
  const bool sc = Skin::starsClique();
  const float radius = sc ? buttonHeight * 0.5f : 3.0f;
  const auto font = AppFont::getBoldFont(13.0f);
  bool showTip = false;

  for (int i = 0; i < static_cast<int>(handles.size()); ++i) {
    const auto& handle = handles[static_cast<size_t>(i)];
    const bool hovered = i == hoveredHandleIndex;
    const auto bounds = handle.bounds;

    if (isBoundary(handle.type)) {
      const auto& edge = handle.note->getEdgePitch();
      const auto centre = bounds.getCentre();
      const float x = centre.x, y = centre.y;
      const float half = noteWidth * 0.5f * (handle.type == HandleType::BoundaryLeft
                                               ? edge.leftFade : edge.rightFade);
      const juce::Colour accent(0xffcfafffu);
      g.setColour(accent.withAlpha(0.65f));
      g.drawLine(x, y, x, noteCentreY, 1.4f);
      g.setColour(accent.withAlpha(0.22f));
      g.drawLine(x - half, y, x + half, y, hovered ? 8.0f : 5.0f);
      juce::ColourGradient beam(accent.withAlpha(0.6f), x - half, y,
                                accent.withAlpha(0.6f), x + half, y, false);
      beam.addColour(0.5, juce::Colours::white);
      g.setGradientFill(beam);
      g.drawLine(x - half, y, x + half, y, hovered ? 4.0f : 2.0f);
      g.setColour(accent);
      for (float end : {x - half, x + half})
        g.fillEllipse(end - 2.0f, y - 2.0f, 4.0f, 4.0f);
      juce::Path pin;
      pin.addRoundedRectangle(bounds.withSizeKeepingCentre(11.0f, 11.0f), 2.5f);
      pin.applyTransform(juce::AffineTransform::rotation(juce::MathConstants<float>::pi / 4, x, y));
      g.setColour(hovered ? juce::Colours::white : juce::Colour(0xffefe6ffu));
      g.fillPath(pin);
      g.setColour(hovered ? accent : juce::Colour(0xff704e9du));
      g.strokePath(pin, juce::PathStrokeType(1.7f));
      if (hovered) showTip = true;
      continue;
    }

    if (sc) {
      g.setColour(juce::Colour(hovered ? 0xff54406cu : 0xff392b4bu));
      g.fillRoundedRectangle(bounds, radius);
      g.setColour(juce::Colour(hovered ? 0xffc397ffu : 0xff6c5981u));
      g.drawRoundedRectangle(bounds.reduced(0.5f), radius, 1.0f);
    } else {
      g.setColour(hovered ? Skin::colour(0xFF3B3B3Au) : Skin::colour(0xFF2E2E2Du));
      g.fillRoundedRectangle(bounds, radius);
    }

    const auto& icon = getIconForType(handle.type);
    const auto value = valueFor(handle.type, *handle.note);
    if (hovered) showTip = true;
    const float iconWidth = bounds.getWidth() < 64.0f ? 12.0f : 16.0f;
    const float gap = bounds.getWidth() < 64.0f ? 2.0f : 4.0f;
    const float contentWidth = std::min(bounds.getWidth() - 8.0f,
                                        iconWidth + gap + textWidth(font, value) + 2.0f);
    auto content = bounds.withSizeKeepingCentre(contentWidth, buttonHeight);
    g.setColour(hovered ? juce::Colours::white : juce::Colour(0xffe8ddf7u));
    const auto iconBox = content.removeFromLeft(iconWidth).withSizeKeepingCentre(iconWidth, 14.0f);
    if (icon.isValid())
      g.drawImage(icon, iconBox, juce::RectanglePlacement::centred, true);
    content.removeFromLeft(gap);
    g.setFont(font);
    g.setColour(sc ? juce::Colour(0xffd8b8ffu) : juce::Colours::white);
    g.drawFittedText(value, content.toNearestInt(), juce::Justification::centredLeft, 1, 0.65f);
  }

  if (showTip) {
    const auto& handle = handles[static_cast<size_t>(hoveredHandleIndex)];
    if (handle.note)
      drawTip(g, captionFor(handle.type), valueFor(handle.type, *handle.note), tipCentreX, tipY);
  }
}

int PitchToolHandles::hitTest(float worldX, float worldY, float tolerance) const {
  // A diamond can be a pixel from a button or nearly touch its neighbour.
  // Prefer an actual hit, then the nearest edge in the shared tolerance.
  int closest = -1;
  float bestDistance = 0.0f;
  for (int i = 0; i < static_cast<int>(handles.size()); ++i) {
    const auto& bounds = handles[static_cast<size_t>(i)].bounds;
    if (!bounds.expanded(tolerance).contains(worldX, worldY)) continue;
    if (bounds.contains(worldX, worldY)) return i;
    const float dx = worldX - std::clamp(worldX, bounds.getX(), bounds.getRight());
    const float dy = worldY - std::clamp(worldY, bounds.getY(), bounds.getBottom());
    const float distance = dx * dx + dy * dy;
    if (closest < 0 || distance < bestDistance) {
      closest = i;
      bestDistance = distance;
    }
  }
  return closest;
}

bool PitchToolHandles::containsLayoutPoint(float worldX, float worldY) const
{
  if (hitTest(worldX, worldY) >= 0) return true;
  for (const auto& handle : handles)
  {
    if (isBoundary(handle.type)) continue;
    auto rowBounds = handle.bounds;
    for (const auto& other : handles)
      if (other.bounds.getY() == handle.bounds.getY())
        rowBounds = rowBounds.getUnion(other.bounds);
    if (rowBounds.contains(worldX, worldY))
      return true;
  }
  return false;
}

juce::Rectangle<float> PitchToolHandles::getLayoutBounds() const
{
  if (handles.empty())
    return {};

  auto layoutBounds = handles.front().bounds;
  for (size_t i = 1; i < handles.size(); ++i)
    layoutBounds = layoutBounds.getUnion(handles[i].bounds);
  return layoutBounds;
}
