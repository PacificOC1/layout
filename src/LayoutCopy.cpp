#include "LayoutCopy.hpp"

#include <cmath>
#include <cstdio>
#include <map>
#include <tuple>
#include <unordered_map>

#include "LevelString.hpp"

namespace layout {
namespace {

using namespace detail;

std::string channel(int id, Rgb c) {
    // The same layout GD writes for a plain channel: rgb, no player colour,
    // no blending, full opacity, no copy.
    return "1_" + std::to_string(c.r) + "_2_" + std::to_string(c.g) + "_3_" + std::to_string(c.b) +
        "_11_255_12_255_13_255_4_-1_6_" + std::to_string(id) + "_7_1_15_1_18_0_8_1";
}

std::string channelString(CopyOptions const& o) {
    std::string out;
    auto add = [&](int id, Rgb c) {
        out += channel(id, c);
        out += '|';
    };
    add(1000, o.background); // BG
    add(1001, o.ground);     // G1
    add(1009, o.ground);     // G2
    add(1013, o.background); // MG
    add(1014, o.background); // MG2
    add(1002, o.line);       // Line
    add(1004, o.main);       // Obj
    add(1003, o.main);       // 3DL
    add(kHazardChannel, o.hazard);
    add(kMainChannel, o.main);
    add(kDetailChannel, o.detail);
    return out;
}

// Triggers whose only effect is on the objects in their target group (51).
// With nothing left in that group they do nothing, so the copy drops them.
bool actsOnlyOnTarget(int id) {
    switch (id) {
        case 901:  // move
        case 1007: // alpha
        case 1049: // toggle
        case 1268: // spawn
        case 1346: // rotate
        case 2067: // scale
        case 1347: // follow
        case 1585: // animate
        case 1814: // follow player Y
        case 3016: // advanced follow
        case 1595: // touch
        case 1611: // count
        case 1811: // instant count
        case 1815: // collision
        case 1812: // on death
        case 3604: // event
            return true;
        default:
            return false;
    }
}

enum class Kind : uint8_t {
    Object,    // gameplay object: kept, recoloured
    Trigger,   // gameplay trigger: kept as it is, unless unused
    Fixed,     // alwaysKeep: kept as it is
    Droppable, // decoration / No Touch: kept hidden only if a trigger needs it
    Visual,    // visual trigger: dropped
};

enum class Reason : uint8_t { None, Decoration, NoTouch, Unused, Duplicate };

struct Obj {
    std::string_view raw;
    int id = 0;
    int target = 0; // key 51
    uint32_t groupsBegin = 0, groupsCount = 0;
    uint32_t refsBegin = 0, refsCount = 0;
    Kind kind = Kind::Object;
    Reason reason = Reason::None; // why a Droppable or a dropped object goes
    bool keep = true;
    bool groupParent = false;
    bool dedupe = false; // block, spike or slope that can be deduplicated
};

// The object as it's written to the copy.
std::string transformed(Obj const& o, ObjectInfo const& in, CopyOptions const& opts) {
    auto obj = KeyValues::parse(o.raw);
    if (o.kind == Kind::Droppable) {
        // Kept only for its position: never drawn.
        obj.set("135", "1"); // hide
        obj.set("507", "1"); // no particles
        if (opts.dropGlow) obj.set("96", "1");
    } else if (o.kind == Kind::Object) {
        obj.set("21", std::to_string(in.hazard ? kHazardChannel : kMainChannel));
        obj.set("22", std::to_string(kDetailChannel));
        obj.removeIf([](std::string const& k) {
            return k == "41" || k == "42" || k == "43" || k == "44"; // HSV
        });
        if (opts.dropGlow) obj.set("96", "1");
    }
    return obj.join();
}

// The same object with keys that only change how it's drawn or edited left
// out, sorted, so stacked copies compare equal.
std::string dedupeKey(std::string const& written) {
    auto kv = KeyValues::parse(written);
    kv.removeIf([](std::string const& k) {
        return k == "20" || k == "61" || k == "24" || k == "25" || k == "155" || k == "156";
    });
    std::sort(kv.items.begin(), kv.items.end());
    return kv.join();
}

// --- Hitbox copy ---------------------------------------------------------

constexpr float kEps = 0.01f;

// Keys a plain solid block may have and still be merged: position, flip,
// rotation, scale, and keys that only change how it's drawn or edited.
// Anything else (groups, Dynamic, ice / non-stick and every other setting
// we don't know) keeps the block as it is.
bool mergeableKey(std::string const& k) {
    static constexpr char const* keys[] = {
        "1",   // id
        "2",   // x
        "3",   // y
        "4",   // flip x
        "5",   // flip y
        "6",   // rotation
        "20",  // editor layer
        "61",  // editor layer 2
        "21",  // main colour channel
        "22",  // detail colour channel
        "24",  // z layer
        "25",  // z order
        "32",  // scale
        "128", // scale x
        "129", // scale y
        "131", // rotation x (warp)
        "132", // rotation y (warp)
        "64",  // don't fade
        "67",  // don't enter
        "96",  // no glow
        "103", // high detail
        "155", "156",
        "507", // no particles
    };
    for (auto key : keys) {
        if (k == key) return true;
    }
    return false;
}

float wrapDegrees(float r) {
    float m = std::fmod(r, 360.f);
    return m < 0 ? m + 360.f : m;
}

// The world hitbox of a block that can be merged, or false.
bool solidBox(KeyValues const& kv, ObjectInfo const& in, Box& box, std::string& classKey) {
    if (!in.known || !in.solid || in.slope || in.hazard || !in.hitboxKnown || !in.hitboxCentred) return false;
    if (in.hitboxWidth <= kEps || in.hitboxHeight <= kEps) return false;
    float x = 0, y = 0, rot = 0, scale = 1, sx = 1, sy = 1;
    bool hasScaleX = false, hasScaleY = false, hasRotX = false, hasRotY = false;
    float rotX = 0, rotY = 0;
    bool highDetail = false;
    for (auto const& [k, v] : kv.items) {
        if (!mergeableKey(k)) return false;
        if (k == "2") x = toFloat(v);
        else if (k == "3") y = toFloat(v);
        else if (k == "6") rot = toFloat(v);
        else if (k == "32") scale = toFloat(v, 1.f);
        else if (k == "128") { sx = toFloat(v, 1.f); hasScaleX = true; }
        else if (k == "129") { sy = toFloat(v, 1.f); hasScaleY = true; }
        else if (k == "131") { rotX = toFloat(v); hasRotX = true; }
        else if (k == "132") { rotY = toFloat(v); hasRotY = true; }
        else if (k == "103") highDetail = isTrue(v);
    }
    if (!hasScaleX) sx = scale;
    if (!hasScaleY) sy = scale;
    if (hasRotX || hasRotY) {
        // Warped (skewed) objects have different X and Y rotations.
        if (hasRotX != hasRotY || std::fabs(rotX - rotY) > kEps) return false;
        rot = rotX;
    }
    float r = wrapDegrees(rot);
    float quarter = std::round(r / 90.f);
    if (std::fabs(r - quarter * 90.f) > kEps) return false; // only right angles have an axis-aligned hitbox
    sx = std::fabs(sx);
    sy = std::fabs(sy);
    if (sx <= kEps || sy <= kEps) return false;
    float w = in.hitboxWidth * sx;
    float h = in.hitboxHeight * sy;
    if (static_cast<int>(quarter) % 2 == 1) std::swap(w, h);
    box = {x - w / 2, y - h / 2, x + w / 2, y + h / 2};
    classKey = highDetail ? "hd" : "";
    return true;
}

std::string number(float v) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.4f", v);
    std::string s = buf;
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    if (s == "-0") s = "0";
    return s;
}

// One scaled block covering `box`, made from the first block it replaces.
std::string mergedObject(std::string const& firstWritten, ObjectInfo const& firstInfo, Box const& box) {
    auto kv = KeyValues::parse(firstWritten);
    kv.removeIf([](std::string const& k) {
        return k == "4" || k == "5" || k == "6" || k == "32" || k == "128" || k == "129" || k == "131" ||
            k == "132";
    });
    float w = box.x1 - box.x0;
    float h = box.y1 - box.y0;
    kv.set("2", number((box.x0 + box.x1) / 2));
    kv.set("3", number((box.y0 + box.y1) / 2));
    kv.set("128", number(w / firstInfo.hitboxWidth));
    kv.set("129", number(h / firstInfo.hitboxHeight));
    return kv.join();
}

} // namespace

std::vector<MergedBox> mergeBoxes(std::vector<Box> const& boxes, float maxSize) {
    // Edges are compared on a 0.01 unit grid, so sorting is exact and
    // positions written with a few decimals still line up.
    auto q = [](float v) { return std::llround(static_cast<double>(v) * 100.0); };

    // Rows: same bottom and top, touching or overlapping left to right.
    std::vector<size_t> order(boxes.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        auto const& p = boxes[a];
        auto const& r = boxes[b];
        return std::tuple(q(p.y0), q(p.y1), q(p.x0), a) < std::tuple(q(r.y0), q(r.y1), q(r.x0), b);
    });
    std::vector<MergedBox> rows;
    for (size_t i : order) {
        auto const& b = boxes[i];
        if (!rows.empty()) {
            auto& cur = rows.back();
            float right = std::max(cur.box.x1, b.x1);
            if (q(cur.box.y0) == q(b.y0) && q(cur.box.y1) == q(b.y1) && q(b.x0) <= q(cur.box.x1) &&
                right - cur.box.x0 <= maxSize + kEps) {
                cur.box.x1 = right;
                cur.members.push_back(i);
                continue;
            }
        }
        rows.push_back({b, {i}});
    }

    // Columns: rows with the same left and right, touching or overlapping
    // bottom to top.
    std::sort(rows.begin(), rows.end(), [&](MergedBox const& p, MergedBox const& r) {
        return std::tuple(q(p.box.x0), q(p.box.x1), q(p.box.y0), p.members.front()) <
            std::tuple(q(r.box.x0), q(r.box.x1), q(r.box.y0), r.members.front());
    });
    std::vector<MergedBox> out;
    for (auto& r : rows) {
        if (!out.empty()) {
            auto& cur = out.back();
            float top = std::max(cur.box.y1, r.box.y1);
            if (q(cur.box.x0) == q(r.box.x0) && q(cur.box.x1) == q(r.box.x1) && q(r.box.y0) <= q(cur.box.y1) &&
                top - cur.box.y0 <= maxSize + kEps) {
                cur.box.y1 = top;
                cur.members.insert(cur.members.end(), r.members.begin(), r.members.end());
                continue;
            }
        }
        out.push_back(std::move(r));
    }
    for (auto& m : out) std::sort(m.members.begin(), m.members.end());
    std::sort(out.begin(), out.end(), [](MergedBox const& p, MergedBox const& r) {
        return p.members.front() < r.members.front();
    });
    return out;
}

bool isVisualTriggerID(int id) {
    if (id >= 2904 && id <= 2924) return true; // shader triggers
    switch (id) {
        case 32:   // enable ghost trail
        case 33:   // disable ghost trail
        case 899:  // colour
        case 1006: // pulse
        case 1520: // shake
        case 1612: // hide player
        case 1613: // show player
        case 1818: // BG effect on
        case 1819: // BG effect off
        case 2016: // camera guide (editor only)
        case 2903: // gradient
        case 2999: // edit middleground
        case 3010: // area tint
        case 3015: // edit area tint
        case 3021: // enter tint
        case 3029: // BG change
        case 3030: // ground change
        case 3031: // middleground change
        case 3606: // BG speed
        case 3608: // spawn particle
        case 3612: // middleground speed
        case 3642: // BPM guide (editor only)
            return true;
        default:
            return false;
    }
}

bool isAlphaTriggerID(int id) {
    switch (id) {
        case 1007: // alpha
        case 3009: // area fade
        case 3014: // edit area fade
        case 3020: // enter fade
            return true;
        default:
            return false;
    }
}

std::string makeLayoutString(std::string const& levelString, Classifier const& classify,
                             CopyOptions const& opts, CopyStats* stats) {
    CopyStats local;
    CopyStats& st = stats ? *stats : local;
    st = {};

    size_t headerEnd = levelString.find(';');
    if (headerEnd == std::string::npos || headerEnd == 0) return {};

    auto header = KeyValues::parse(std::string_view(levelString).substr(0, headerEnd));
    if (header.items.empty() || header.items.front().first.empty() ||
        header.items.front().first[0] != 'k') {
        return {};
    }
    int const spawn = spawnGroup(std::string_view(levelString).substr(0, headerEnd));
    header.removeIf(isOldColourKey);
    header.set("kS38", channelString(opts));

    std::unordered_map<int, ObjectInfo> cache;
    auto info = [&](int id) -> ObjectInfo const& {
        auto it = cache.find(id);
        if (it == cache.end()) it = cache.emplace(id, classify ? classify(id) : ObjectInfo{}).first;
        return it->second;
    };
    auto isVisual = [&](int id, ObjectInfo const& in) {
        if (opts.dropVisualTriggers && (isVisualTriggerID(id) || (in.known && in.colorTrigger))) return true;
        return opts.dropAlphaTriggers && isAlphaTriggerID(id);
    };

    // Pass 1: read every object once, without copying it.
    std::vector<Obj> objs;
    std::vector<int> groupPool;
    std::vector<int> refPool;
    std::string_view all(levelString);
    size_t start = headerEnd + 1;
    while (start < all.size()) {
        size_t end = all.find(';', start);
        if (end == std::string_view::npos) end = all.size();
        std::string_view raw = all.substr(start, end - start);
        start = end + 1;
        if (raw.empty()) continue;

        Obj o;
        o.raw = raw;
        o.id = -1;
        bool noTouch = false;
        auto refKeys = std::span<char const* const>{};
        // The ID is almost always first, but don't rely on it.
        forEachPair(raw, [&](std::string_view k, std::string_view v) {
            if (k == "1") o.id = toInt(v, -1);
        });
        if (o.id < 0) continue; // not an object
        ++st.total;
        refKeys = positionalKeys(o.id);
        o.groupsBegin = static_cast<uint32_t>(groupPool.size());
        o.refsBegin = static_cast<uint32_t>(refPool.size());
        forEachPair(raw, [&](std::string_view k, std::string_view v) {
            if (k == "57") forEachGroup(v, [&](int g) { groupPool.push_back(g); });
            else if (k == "33") { if (int g = toInt(v); g > 0) groupPool.push_back(g); }
            else if (k == "51") o.target = toInt(v);
            else if (k == "121" || k == "134") noTouch = noTouch || isTrue(v);
            else if (k == "34" || k == "279") o.groupParent = o.groupParent || isTrue(v);
            for (auto rk : refKeys) {
                if (k == rk) {
                    if (int g = toInt(v); g > 0) refPool.push_back(g);
                }
            }
        });
        o.groupsCount = static_cast<uint32_t>(groupPool.size()) - o.groupsBegin;
        o.refsCount = static_cast<uint32_t>(refPool.size()) - o.refsBegin;

        ObjectInfo const& in = info(o.id);
        if (alwaysKeep(o.id)) {
            o.kind = Kind::Fixed;
        } else if (in.known && in.trigger) {
            o.kind = isVisual(o.id, in) ? Kind::Visual : Kind::Trigger;
        } else if (in.known && in.decoration) {
            o.kind = Kind::Droppable;
            o.reason = Reason::Decoration;
        } else if (opts.dropNoTouch && noTouch) {
            o.kind = Kind::Droppable;
            o.reason = Reason::NoTouch;
        } else if (!in.known && isVisual(o.id, in)) {
            o.kind = Kind::Visual;
        } else {
            o.kind = Kind::Object;
            o.dedupe = in.known && (in.solid || in.hazard);
        }
        o.keep = o.kind != Kind::Visual;
        objs.push_back(o);
    }

    auto groupsOf = [&](Obj const& o) {
        return std::span<int const>(groupPool.data() + o.groupsBegin, o.groupsCount);
    };
    auto refsOf = [&](Obj const& o) {
        return std::span<int const>(refPool.data() + o.refsBegin, o.refsCount);
    };

    // Pass 2: decide what stays. Dropping an unused trigger can empty another
    // group (a spawn trigger's, say) or free a decoration anchor, so repeat
    // until nothing changes. Stopping early is always safe: it only keeps
    // more than it needs to.
    GroupSet anchors;
    GroupSet members;
    constexpr int kMaxRounds = 64;
    for (int round = 0; round < kMaxRounds; ++round) {
        anchors.clear();
        anchors.add(spawn); // the player starts at this group's object
        for (auto const& o : objs) {
            if (o.keep && o.kind != Kind::Droppable) {
                for (int g : refsOf(o)) anchors.add(g);
            }
        }
        for (auto& o : objs) {
            if (o.kind != Kind::Droppable) continue;
            o.keep = o.groupParent ||
                std::ranges::any_of(groupsOf(o), [&](int g) { return anchors.has(g); });
        }
        if (!opts.dropUnusedTriggers) break;

        members.clear();
        for (auto const& o : objs) {
            if (o.keep) {
                for (int g : groupsOf(o)) members.add(g);
            }
        }
        bool changed = false;
        for (auto& o : objs) {
            if (!o.keep || o.kind == Kind::Fixed || o.kind == Kind::Droppable) continue;
            if (!actsOnlyOnTarget(o.id) || o.target <= 0 || members.has(o.target)) continue;
            o.keep = false;
            o.reason = Reason::Unused;
            changed = true;
        }
        if (!changed) break;
    }

    // Pass 3: write what stays, dropping stacked duplicates on the way.
    std::string out = header.join();
    out += ';';
    // Dedupe key hash -> the first object with it. Only hashes are stored, so
    // a level with half a million blocks doesn't keep a second copy of them;
    // a hash match is confirmed by comparing the real keys.
    std::unordered_map<size_t, size_t> seen;
    // Hitbox copy: plain solid blocks by class (High Detail or not), merged
    // after everything else is written.
    struct SolidClass {
        std::vector<Box> boxes;
        std::vector<size_t> objects; // index into objs
        std::vector<std::string> written;
    };
    std::map<std::string, SolidClass> solids;
    for (size_t i = 0; i < objs.size(); ++i) {
        auto& o = objs[i];
        if (!o.keep) {
            switch (o.reason) {
                case Reason::Decoration: ++st.droppedDecoration; break;
                case Reason::NoTouch: ++st.droppedNoTouch; break;
                case Reason::Unused: ++st.droppedUnused; break;
                default: ++st.droppedTriggers; break;
            }
            continue;
        }
        ObjectInfo const& in = info(o.id);
        std::string written = transformed(o, in, opts);
        if (opts.dropDuplicates && o.dedupe) {
            std::string key = dedupeKey(written);
            auto [it, fresh] = seen.emplace(std::hash<std::string>{}(key), i);
            if (!fresh) {
                auto const& first = objs[it->second];
                if (dedupeKey(transformed(first, info(first.id), opts)) == key) {
                    o.keep = false;
                    o.reason = Reason::Duplicate;
                    ++st.droppedDuplicates;
                    continue;
                }
            }
        }
        if (opts.mergeSolids && o.kind == Kind::Object) {
            Box box;
            std::string classKey;
            if (solidBox(KeyValues::parse(written), in, box, classKey)) {
                auto& cls = solids[classKey];
                cls.boxes.push_back(box);
                cls.objects.push_back(i);
                cls.written.push_back(std::move(written));
                continue;
            }
        }
        ++st.kept;
        if (o.kind == Kind::Droppable) ++st.anchors;
        out += written;
        out += ';';
    }

    // Hitbox copy: the plain solid blocks, as few scaled blocks as cover the
    // same hitboxes.
    for (auto& [key, cls] : solids) {
        for (auto const& m : mergeBoxes(cls.boxes, opts.maxMergeSize)) {
            size_t first = m.members.front();
            ++st.kept;
            if (m.members.size() == 1) {
                out += cls.written[first];
            } else {
                st.mergedSolids += static_cast<int>(m.members.size());
                ++st.mergedBlocks;
                out += mergedObject(cls.written[first], info(objs[cls.objects[first]].id), m.box);
            }
            out += ';';
        }
    }
    return out;
}

std::string copyLevelName(std::string const& original, std::string const& suffix) {
    constexpr size_t kMax = 20;
    std::string base = original.empty() ? std::string("Level") : original;
    if (base.size() + suffix.size() > kMax) {
        base.resize(kMax - suffix.size());
        while (!base.empty() && base.back() == ' ') base.pop_back();
    }
    return base + suffix;
}

std::string layoutLevelName(std::string const& original) {
    return copyLevelName(original, " layout");
}

} // namespace layout
