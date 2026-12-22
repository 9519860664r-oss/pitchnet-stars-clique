#pragma once

#include "../../JuceHeader.h"
#include "../../Models/Note.h"
#include "CoordinateMapper.h"
#include <vector>

class Project;

/**
 * The controls shown around the note under the pointer: three small icon
 * buttons above it (left slope, modulation, right slope) and three below
 * (drift, amplitude, formant). Pointing at a button shows its name and the
 * note's value above the note; dragging it up or down changes the value; a
 * double-click puts it back to its default.
 */
class PitchToolHandles {
public:
  enum class HandleType {
    TiltLeft,
    TiltRight,
    Vibrato,
    PitchDrift,
    Formant,
    Amplitude,
    SmoothLeft,
    SmoothRight,
    BoundaryLeft,
    BoundaryRight,
    None
  };

  static constexpr bool isBoundary(HandleType type) {
    return type == HandleType::BoundaryLeft || type == HandleType::BoundaryRight;
  }

  // The hover shadow belongs to the note, independently of its control rows.
  static constexpr float minimumHoverWidth = 98.0f;
  static constexpr float buttonWidth = 80.0f;
  static constexpr float buttonHeight = 24.0f;
  static constexpr float buttonGap = 4.0f;
  static constexpr float rowGap = 14.0f; // space for the 18 px fade pins
  static constexpr float buttonGroupWidth = buttonWidth * 3.0f + buttonGap * 2.0f;
  static constexpr float tipHeight = 20.0f;
  /** Top of the value tip for a note whose hover area starts at `hoverTop`:
      just above the upper row of buttons. A drag shows its value there too. */
  static float tipTop(float hoverTop)
  {
    return hoverTop - rowGap - buttonHeight - 4.0f - tipHeight;
  }
  /** The value tip: `caption` (may be empty) and `value` in one capsule,
      centred on `centreX`, its top at `top`. */
  static void drawTip(juce::Graphics& g, const juce::String& caption, const juce::String& value,
                      float centreX, float top);

  struct Handle {
    HandleType type;
    juce::Rectangle<float> bounds;  // World coordinates (matches mouse event coordinates)
    Note* note;  // Associated note (for per-note handles)
  };

  PitchToolHandles();

  /** The control's name, as in the Note Inspector. */
  static juce::String captionFor(HandleType type);
  /** The note's value for the control, with its unit. */
  static juce::String valueFor(HandleType type, const Note& note);

  /**
   * Update handle positions based on current note selection.
   * Call this when selection changes or viewport moves.
   */
  void updateHandles(const std::vector<Note*>& selectedNotes,
                     const CoordinateMapper& mapper,
                     const juce::Rectangle<float>& hoverBounds = {},
                     juce::Range<float> viewport = {},
                     juce::Range<float> verticalViewport = {},
                     const Project* pitchSource = nullptr);

  /**
   * Draw all handles to graphics context.
   */
  void draw(juce::Graphics& g) const;

  /**
   * Hit-test for mouse interaction.
   * @param worldX Mouse X in world coordinates
   * @param worldY Mouse Y in world coordinates
   * @param tolerance How far outside a button still counts, in pixels
   * @return Index of hit handle, or -1 if no hit
   */
  int hitTest(float worldX, float worldY, float tolerance = 2.0f) const;

  /** Whether a point lies inside a handle row, including gaps within that row. */
  bool containsLayoutPoint(float worldX, float worldY) const;

  /** Keep preview/reset on the visible side of the controls and tooltip. */
  juce::Point<float> previewPosition(float width, float height) const {
    const auto bounds = getLayoutBounds();
    float y = std::max({noteBottom, bounds.getBottom(), tipY + tipHeight}) + 5.0f;
    if (!visibleY.isEmpty() && y + height > visibleY.getEnd()) {
      const float above = std::min(bounds.getY(), tipY) - height - 5.0f;
      if (above >= visibleY.getStart()) y = above;
    }
    return {tipCentreX - width * 0.5f, y};
  }

  /** Bounding box of both rows and their fade pins. */
  juce::Rectangle<float> getLayoutBounds() const;

  /**
   * Get handle at index.
   */
  const Handle& getHandle(int index) const { return handles[static_cast<size_t>(index)]; }

  /**
   * Get all handles.
   */
  const std::vector<Handle>& getHandles() const { return handles; }

  /**
   * Clear all handles (call when selection is empty).
   */
  void clear() { handles.clear(); }

  /**
   * Check if any handles are visible.
   */
  bool isEmpty() const { return handles.empty(); }

  /**
   * Set the index of the currently hovered handle.
   * @param index Index of handle, or -1 for none.
   */
  void setHoveredHandleIndex(int index) { hoveredHandleIndex = index; }

private:
  std::vector<Handle> handles;
  int hoveredHandleIndex = -1;
  // Where the hovered button's value is shown: over the middle of the note's
  // hover area, above the upper row.
  float tipCentreX = 0.0f;
  float noteWidth = 0.0f, noteCentreY = 0.0f, noteBottom = 0.0f;
  float tipY = 0.0f;
  juce::Range<float> visibleY;
  // Keep decoded icon data scoped to the component instead of function-local
  // statics, which can outlive the plug-in editor in Windows hosts.
  juce::Image leftTiltIcon;
  juce::Image vibratoIcon;
  juce::Image driftIcon;
  juce::Image formantIcon;
  juce::Image amplitudeIcon;
  juce::Image rightTiltIcon;

  const juce::Image& getIconForType(HandleType type) const;
};
