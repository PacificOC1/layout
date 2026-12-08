#pragma once

// Pure logic for the layout copy: takes a decompressed GD level string and
// returns a new one with only the gameplay objects, in plain colours.
// No Geode or cocos includes, so it can be unit-tested on any machine.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace layout {

struct Rgb {
    uint8_t r = 255, g = 255, b = 255;
};

// What the game says about one object ID. Filled in from the live level's
// objects, so every rule follows GD's own classification.
struct ObjectInfo {
    bool known = false;        // false: we couldn't classify it, so it's kept
    bool decoration = false;   // GameObjectType::Decoration
    bool trigger = false;      // m_isTrigger
    bool colorTrigger = false; // m_isColorTrigger (also the old 1.x/2.0 ones)
    bool hazard = false;       // spikes, saws, hazard slopes
    bool solid = false;        // GameObjectType::Solid or Slope: plain collision
    bool particle = false;     // ParticleGameObject (custom and built-in particle objects)
    int mainChannel = 0;       // default colour channel of its base sprite (0: unknown)
    int detailChannel = -1;    // default colour channel of its detail sprite (-1: has none)
    bool slope = false;        // GameObjectType::Slope (never merged)
    // Its hitbox at scale 1, rotation 0, read from the game (GameObject::
    // getObjectRect). Only hitboxes centred on the object are used by the
    // hitbox copy, so the offset isn't kept.
    bool hitboxKnown = false;
    bool hitboxCentred = false;
    float hitboxWidth = 0.f;
    float hitboxHeight = 0.f;
};

using Classifier = std::function<ObjectInfo(int id)>;

struct CopyOptions {
    bool dropNoTouch = true;        // drop objects with No Touch (121) or Passable (134)
    bool dropVisualTriggers = true; // colour, pulse, shake, gradient, shader, BG/ground/MG change...
    bool dropAlphaTriggers = true;  // alpha and fade triggers (opacity never affects gameplay)
    bool dropUnusedTriggers = true; // move, spawn, toggle... triggers whose target group is empty
    bool dropDuplicates = true;     // exact copies of a block, spike or slope stacked on each other
    bool dropGlow = true;           // sets No Glow (96) on what's kept
    // Hitbox copy: plain solid blocks (no groups, no special settings, a
    // centred hitbox, rotated by a multiple of 90) are replaced by as few
    // scaled blocks as cover the same hitboxes. Off for the layout copy.
    bool mergeSolids = false;
    float maxMergeSize = 120.f;     // largest side of a merged block, in units (30 = one block)
    Rgb background{40, 40, 40};
    Rgb ground{25, 25, 25};
    Rgb line{255, 255, 255};
    Rgb main{255, 255, 255};
    Rgb detail{160, 160, 160};
    Rgb hazard{255, 255, 255};
};

// Colour channels the copy assigns to every kept object.
constexpr int kHazardChannel = 997;
constexpr int kMainChannel = 998;
constexpr int kDetailChannel = 999;

struct CopyStats {
    int total = 0;          // objects in the original
    int kept = 0;           // includes `anchors`
    int anchors = 0;        // decoration / No Touch kept hidden, because a trigger uses their position
    int droppedDecoration = 0;
    int droppedNoTouch = 0;
    int droppedTriggers = 0; // visual, alpha and fade triggers
    int droppedUnused = 0;   // triggers that targeted an empty group
    int droppedDuplicates = 0;
    int mergedSolids = 0;   // hitbox copy: solid blocks replaced by merged blocks
    int mergedBlocks = 0;   // hitbox copy: blocks written in their place
};

// Purely visual triggers that aren't flagged as colour triggers.
bool isVisualTriggerID(int id);

// Alpha and fade triggers.
bool isAlphaTriggerID(int id);

// Builds the layout level string. `levelString` is the decompressed string
// ("kS38,...;1,1,2,15,3,15;..."). Returns an empty string if it has no header.
//
// Decoration and No Touch objects are dropped unless a kept trigger needs
// their position (a rotate centre, a move or teleport target, a follow
// group...) or they're a group parent. Those are kept with Hide (135) on, so
// the layout still plays exactly like the original.
std::string makeLayoutString(std::string const& levelString, Classifier const& classify,
                             CopyOptions const& opts, CopyStats* stats = nullptr);

// "Stereo Madness" + " layout" -> "Stereo Madnes layout", cut to GD's 20
// character limit.
std::string copyLevelName(std::string const& original, std::string const& suffix);

std::string layoutLevelName(std::string const& original);

// One solid hitbox, as an axis-aligned rectangle (x0 < x1, y0 < y1).
struct Box {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};

// Covers exactly the union of `boxes` with fewer boxes: first joins boxes in
// the same row (same bottom and top) that touch or overlap, then joins the
// results in the same column (same left and right). No result is longer than
// `maxSize` on either side unless an input already was. The union never
// changes. Each result lists the inputs it covers in `members`.
struct MergedBox {
    Box box;
    std::vector<size_t> members;
};
std::vector<MergedBox> mergeBoxes(std::vector<Box> const& boxes, float maxSize);

} // namespace layout
