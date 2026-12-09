#include <Geode/Geode.hpp>
#include <Geode/modify/GameObject.hpp>
#include <Geode/modify/ParticleGameObject.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/ShaderLayer.hpp>
#include <Geode/ui/BasedButtonSprite.hpp>
#include <Geode/ui/GeodeUI.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/utils/base64.hpp>

#include <cmath>
#include <memory>
#include <unordered_map>

#include "DetailCopy.hpp"
#include "LayoutCopy.hpp"

using namespace geode::prelude;

// Layout view: while it's on, the current level draws only its gameplay
// objects, in plain colours, over a plain background.
//
// How it works:
// - Decoration (GameObjectType::Decoration), and No Touch / Passable
//   objects if that setting is on, are kept in the level but never drawn:
//   GameObject::setVisible and setOpacity are clamped for them. They still
//   exist, so groups, keyframes and anything else that points at them keep
//   working exactly as normal.
// - Every colour GD gives a gameplay object goes through
//   GameObject::updateMainColor / updateSecondaryColor. We swap the colour
//   there, so colour triggers, pulses and HSV all end up plain.
// - Background, middleground, ground, gradients, glow, particles and shaders
//   are hidden or tinted every frame after GD's own visibility update.
// - Physics, hitboxes and triggers are never touched.

namespace lv {

struct Colours {
    ccColor3B main{255, 255, 255};
    ccColor3B detail{160, 160, 160};
    ccColor3B hazard{255, 255, 255};
    ccColor3B background{40, 40, 40};
    ccColor3B ground{25, 25, 25};
    ccColor3B line{255, 255, 255};
};

bool s_on = false;              // layout view is active in s_layer
bool s_inInit = false;          // s_layer is still inside PlayLayer::init
PlayLayer* s_layer = nullptr;   // the level we applied it to
Colours s_colours;
bool s_hideNoTouch = true;
bool s_showInvisible = true;
bool s_hideParticles = true;
bool s_skipShaders = true;
CCLayerColor* s_backdrop = nullptr; // plain background, a child of s_layer

ccColor3B colourSetting(char const* key) {
    return Mod::get()->getSettingValue<ccColor3B>(key);
}

void loadSettings() {
    auto mod = Mod::get();
    s_colours.main = colourSetting("object-colour");
    s_colours.detail = colourSetting("detail-colour");
    s_colours.hazard = colourSetting("hazard-colour");
    s_colours.background = colourSetting("background-colour");
    s_colours.ground = colourSetting("ground-colour");
    s_colours.line = colourSetting("line-colour");
    s_hideNoTouch = mod->getSettingValue<bool>("hide-no-touch");
    s_showInvisible = mod->getSettingValue<bool>("show-invisible");
    s_hideParticles = mod->getSettingValue<bool>("hide-particles");
    s_skipShaders = mod->getSettingValue<bool>("skip-shaders");
}

bool enabledSetting() {
    return Mod::get()->getSettingValue<bool>("enabled");
}

bool active() {
    return s_on && s_layer && (s_inInit || PlayLayer::get() == s_layer);
}

bool isPlayer(GameObject* obj) {
    return s_layer && (obj == s_layer->m_player1 || obj == s_layer->m_player2);
}

bool isHazard(GameObject* obj) {
    switch (obj->m_objectType) {
        case GameObjectType::Hazard:
        case GameObjectType::AnimatedHazard:
            return true;
        case GameObjectType::Slope:
            return obj->m_slopeIsHazard;
        default:
            return false;
    }
}

// Objects the layout view never draws.
bool isHidden(GameObject* obj) {
    if (obj->m_isTrigger) return false; // invisible in a real attempt anyway
    if (obj->m_objectType == GameObjectType::Decoration) return true;
    if (s_hideNoTouch && (obj->m_isNoTouch || obj->m_isPassable)) return true;
    return false;
}

// Whether our hooks should change this object right now.
bool handles(GameObject* obj) {
    return active() && !isPlayer(obj);
}

void tintTree(CCNode* node, ccColor3B colour) {
    if (!node) return;
    if (auto rgba = typeinfo_cast<CCRGBAProtocol*>(node)) rgba->setColor(colour);
    for (auto child : CCArrayExt<CCNode*>(node->getChildren())) tintTree(child, colour);
}

// Gradient layers are kept in a CCDictionary; we only need its values.
void setGradientsVisible(PlayLayer* pl, bool visible) {
    if (!pl->m_gradientLayers) return;
    for (auto element = pl->m_gradientLayers->m_pElements; element;
         element = static_cast<CCDictElement*>(element->hh.next)) {
        if (auto node = typeinfo_cast<CCNode*>(element->getObject())) node->setVisible(visible);
    }
}

void ensureBackdrop(PlayLayer* pl) {
    if (s_backdrop && s_backdrop->getParent() == pl) {
        s_backdrop->setColor(s_colours.background);
        s_backdrop->setVisible(true);
        return;
    }
    // Behind every other child of the play layer, and big enough to cover
    // the screen through camera zoom and rotation.
    int lowest = 0;
    for (auto child : CCArrayExt<CCNode*>(pl->getChildren())) lowest = std::min(lowest, child->getZOrder());
    auto win = CCDirector::get()->getWinSize();
    s_backdrop = CCLayerColor::create(ccc4(s_colours.background.r, s_colours.background.g, s_colours.background.b, 255),
                                      win.width * 4.f, win.height * 4.f);
    s_backdrop->setPosition({-win.width * 1.5f, -win.height * 1.5f});
    s_backdrop->setID("backdrop"_spr);
    pl->addChild(s_backdrop, lowest - 1);
}

// Runs every frame after GD's own visibility update, and once when the view
// is switched on.
void enforceScenery(PlayLayer* pl) {
    ensureBackdrop(pl);
    if (pl->m_background) pl->m_background->setVisible(false);
    if (pl->m_middleground) pl->m_middleground->setVisible(false);
    for (auto ground : {pl->m_groundLayer, pl->m_groundLayer2}) {
        if (!ground) continue;
        tintTree(ground->m_ground1Sprite, s_colours.ground);
        tintTree(ground->m_ground2Sprite, s_colours.ground);
        if (ground->m_lineSprite) ground->m_lineSprite->setColor(s_colours.line);
    }
    setGradientsVisible(pl, false);
}

void hideExtras(GameObject* obj, bool hidden) {
    if (obj->m_glowSprite) obj->m_glowSprite->setVisible(false);
    if (obj->m_particle && (hidden || s_hideParticles)) obj->m_particle->setVisible(false);
}

// Switches the view on or off in a running level.
void apply(PlayLayer* pl, bool on) {
    if (!pl) return;
    loadSettings();

    if (on) {
        s_layer = pl;
        s_on = true;
        enforceScenery(pl);
        for (auto obj : CCArrayExt<GameObject*>(pl->m_objects)) {
            if (!obj || isPlayer(obj)) continue;
            bool hidden = isHidden(obj);
            if (hidden) {
                obj->setVisible(false);
            } else {
                obj->updateMainColor(isHazard(obj) ? s_colours.hazard : s_colours.main);
                obj->updateSecondaryColor(s_colours.detail);
            }
            hideExtras(obj, hidden);
        }
        return;
    }

    // Switching off mid-level is best effort: GD only pushes some colours
    // when they change, so we ask it to recolour every object, and show
    // what we hid. Re-opening the level always restores everything exactly.
    bool wasOn = s_on && s_layer == pl;
    s_on = false;
    if (!wasOn) return;
    if (s_backdrop) s_backdrop->setVisible(false);
    if (pl->m_background) pl->m_background->setVisible(true);
    if (pl->m_middleground) pl->m_middleground->setVisible(true);
    setGradientsVisible(pl, true);
    for (auto obj : CCArrayExt<GameObject*>(pl->m_objects)) {
        if (!obj || isPlayer(obj) || obj->m_isTrigger) continue;
        if (isHidden(obj) && !obj->m_isGroupDisabled && !obj->m_isHide) {
            obj->setVisible(true);
        }
        if (obj->m_glowSprite && !obj->m_hasNoGlow) obj->m_glowSprite->setVisible(true);
        if (obj->m_particle && !obj->m_hasNoParticles) obj->m_particle->setVisible(true);
        pl->manualUpdateObjectColors(obj);
    }
}

void toggle() {
    Mod::get()->setSettingValue<bool>("enabled", !enabledSetting());
    // The settings listener below does the actual switching.
}

} // namespace lv

// ---------------------------------------------------------------------------
// Objects

class $modify(LVGameObject, GameObject) {
    void setVisible(bool visible) {
        if (visible && lv::handles(this) && lv::isHidden(this)) visible = false;
        GameObject::setVisible(visible);
    }

    void setOpacity(unsigned char opacity) {
        if (!lv::handles(this)) return GameObject::setOpacity(opacity);
        bool hidden = lv::isHidden(this);
        if (hidden) opacity = 0;
        else if (lv::s_showInvisible && !m_isTrigger) opacity = 255;
        GameObject::setOpacity(opacity);
        lv::hideExtras(this, hidden);
    }

    void updateMainColor(ccColor3B const& colour) {
        if (!lv::handles(this) || lv::isHidden(this)) return GameObject::updateMainColor(colour);
        GameObject::updateMainColor(lv::isHazard(this) ? lv::s_colours.hazard : lv::s_colours.main);
    }

    void updateSecondaryColor(ccColor3B const& colour) {
        if (!lv::handles(this) || lv::isHidden(this)) return GameObject::updateSecondaryColor(colour);
        GameObject::updateSecondaryColor(lv::s_colours.detail);
    }

    void claimParticle() {
        GameObject::claimParticle();
        if (lv::handles(this)) lv::hideExtras(this, lv::isHidden(this));
    }
};

class $modify(LVParticleGameObject, ParticleGameObject) {
    // Particle objects are decoration, but their emitter isn't the object's
    // own sprite, so it needs hiding separately.
    void claimParticle() {
        ParticleGameObject::claimParticle();
        if (lv::handles(this) && m_particle) m_particle->setVisible(false);
    }
};

// ---------------------------------------------------------------------------
// The level

class $modify(LVPlayLayer, PlayLayer) {
    // GD 2.2091 dropped init's useReplay argument.
    bool init(GJGameLevel* level, bool dontCreateObjects) {
        lv::loadSettings();
        lv::s_layer = this;
        lv::s_on = lv::enabledSetting();
        lv::s_backdrop = nullptr;
        lv::s_inInit = true;
        if (!PlayLayer::init(level, dontCreateObjects)) {
            lv::s_inInit = false;
            lv::s_layer = nullptr;
            lv::s_on = false;
            return false;
        }
        lv::s_inInit = false;
        if (lv::s_on) lv::apply(this, true);
        return true;
    }

    void updateVisibility(float dt) {
        PlayLayer::updateVisibility(dt);
        if (lv::s_on && lv::s_layer == this) lv::enforceScenery(this);
    }

    void toggleGlitter(bool visible) {
        if (lv::s_on && lv::s_layer == this) visible = false;
        PlayLayer::toggleGlitter(visible);
    }

    void onQuit() {
        if (lv::s_layer == this) {
            lv::s_on = false;
            lv::s_layer = nullptr;
            lv::s_backdrop = nullptr;
        }
        PlayLayer::onQuit();
    }
};

class $modify(LVShaderLayer, ShaderLayer) {
    // Draws the level without the shader pass. The render-texture sprite is
    // hidden for that frame in case it's a child, so a stale shader frame
    // can't be drawn over the level. Only done when the level is one of our
    // own children: otherwise drawing them directly wouldn't draw the level,
    // so the shaders are left on rather than risk a black screen.
    void visit() {
        if (!lv::s_skipShaders || !lv::s_on || !lv::s_layer || m_gameLayer != lv::s_layer ||
            m_gameLayer->getParent() != this) {
            return ShaderLayer::visit();
        }
        bool spriteVisible = m_sprite && m_sprite->isVisible();
        if (m_sprite) m_sprite->setVisible(false);
        CCNode::visit();
        if (m_sprite) m_sprite->setVisible(spriteVisible);
    }
};

// ---------------------------------------------------------------------------
// Layout copy

namespace lv {

layout::Rgb rgb(ccColor3B c) {
    return {c.r, c.g, c.b};
}

layout::ObjectInfo infoFor(GameObject* obj) {
    layout::ObjectInfo info;
    info.known = true;
    info.decoration = obj->m_objectType == GameObjectType::Decoration;
    info.trigger = obj->m_isTrigger;
    info.colorTrigger = obj->m_isColorTrigger;
    info.hazard = isHazard(obj);
    info.solid = obj->m_objectType == GameObjectType::Solid || obj->m_objectType == GameObjectType::Slope;
    info.slope = obj->m_objectType == GameObjectType::Slope;
    info.particle = typeinfo_cast<ParticleGameObject*>(obj) != nullptr;
    if (obj->m_baseColor) info.mainChannel = obj->m_baseColor->m_defaultColorID;
    info.detailChannel = obj->m_detailColor ? obj->m_detailColor->m_defaultColorID : -1;
    return info;
}

// Reads an object's hitbox size the way GD uses it (GameObject::getObjectRect)
// into `info`. Only objects at scale 1 and turned by a multiple of 90 degrees
// are used, so the rect is the plain hitbox; returns false for others. The
// hitbox counts as centred when the rect's middle is on the object's
// position (GD's own position or the node's; some objects offset their box).
bool readHitbox(GameObject* obj, layout::ObjectInfo& info) {
    if (std::fabs(std::fabs(obj->getScaleX()) - 1.f) > 0.001f) return false;
    if (std::fabs(std::fabs(obj->getScaleY()) - 1.f) > 0.001f) return false;
    float r = std::fmod(obj->getObjectRotation(), 360.f);
    if (r < 0) r += 360.f;
    float quarter = std::round(r / 90.f);
    if (std::fabs(r - quarter * 90.f) > 0.01f) return false;
    auto const& rect = obj->getObjectRect();
    float w = rect.size.width;
    float h = rect.size.height;
    if (w <= 0.01f || h <= 0.01f) return false;
    if (static_cast<int>(quarter) % 2 == 1) std::swap(w, h);
    auto centredOn = [&](float x, float y) {
        return std::fabs(rect.getMidX() - x) < 0.05f && std::fabs(rect.getMidY() - y) < 0.05f;
    };
    auto node = obj->getPosition();
    info.hitboxKnown = true;
    info.hitboxCentred = centredOn(static_cast<float>(obj->m_positionX), static_cast<float>(obj->m_positionY)) ||
        centredOn(node.x, node.y);
    info.hitboxWidth = w;
    info.hitboxHeight = h;
    return true;
}

// Your own level, uploaded and downloaded again (so it's no longer an
// editor level).
bool isOwnLevel(GJGameLevel* level) {
    int account = GJAccountManager::get()->m_accountID;
    if (account > 0 && level->m_accountID.value() == account) return true;
    int user = GameManager::get()->m_playerUserID.value();
    return user > 0 && level->m_userID.value() == user;
}

bool copyAllowed(GJGameLevel* level, std::string& why) {
    switch (level->m_levelType) {
        case GJLevelType::Editor:
        case GJLevelType::Main:
            return true;
        default:
            break;
    }
    if (level->m_password.value() == 1) return true; // free to copy
    if (isOwnLevel(level)) return true;
    why = "This level isn't free to copy, so the mod won't save a copy of it. "
          "The layout view itself still works.";
    return false;
}

// The open level's decompressed string, or an error for the popup.
std::string readLevel(PlayLayer* pl, std::string& raw) {
    if (!pl || !pl->m_level) return "No level is open.";
    auto level = pl->m_level;

    std::string why;
    if (!copyAllowed(level, why)) return why;

    std::string data = level->m_levelString;
#ifndef GEODE_IS_IOS // LevelTools::getLevel has no iOS address in the 2.2091 bindings
    if (data.empty() && level->m_levelType == GJLevelType::Main) {
        if (auto full = LevelTools::getLevel(level->m_levelID.value(), false)) data = full->m_levelString;
    }
#endif
    if (data.empty()) return "Couldn't read this level's data.";

    if (data.starts_with("kS") || data.starts_with("kA")) {
        raw = data;
    } else {
        raw = ZipUtils::decompressString(data, false, 0);
    }
    if (raw.empty()) return "Couldn't unpack this level's data.";
    return {};
}

// Classifies every object ID the way GD does, using the objects this level
// already created (GD only sets types like Decoration while it loads a level,
// so a fresh GameObject::createWithKey object can't be asked: v0.3.1 did, and
// kept almost all decoration). Objects with No Touch or Passable aren't used
// when the ID has others: GD gives a No Touch hazard the Decoration type, so
// when a level's first saw of an ID had No Touch, every saw with that ID was
// left out (v0.3.0 and before, seen on ID 678). IDs that aren't loaded here
// (low detail mode skips some) get a throwaway object to ask.
//
// Hitboxes (for the hitbox copy) come from the first object of each ID at
// scale 1 and a right-angle rotation, whatever its flags. IDs with none of
// those have no known hitbox, so their blocks are never merged.
layout::Classifier classifierFor(PlayLayer* pl) {
    auto known = std::make_shared<std::unordered_map<int, layout::ObjectInfo>>();
    auto noTouchOnly = std::make_shared<std::unordered_map<int, layout::ObjectInfo>>();
    auto hitboxes = std::make_shared<std::unordered_map<int, layout::ObjectInfo>>();
    for (auto obj : CCArrayExt<GameObject*>(pl->m_objects)) {
        if (!obj) continue;
        if (!hitboxes->contains(obj->m_objectID)) {
            layout::ObjectInfo hit;
            if (readHitbox(obj, hit)) hitboxes->emplace(obj->m_objectID, hit);
        }
        if (known->contains(obj->m_objectID)) continue;
        if (obj->m_isNoTouch || obj->m_isPassable) {
            noTouchOnly->try_emplace(obj->m_objectID, infoFor(obj));
            continue;
        }
        known->emplace(obj->m_objectID, infoFor(obj));
    }
    return [known, noTouchOnly, hitboxes](int id) -> layout::ObjectInfo {
        layout::ObjectInfo info;
        auto fromLevel = known->find(id);
        auto fromNoTouch = noTouchOnly->find(id);
        if (fromLevel != known->end()) {
            info = fromLevel->second;
        } else if (fromNoTouch != noTouchOnly->end()) {
            info = fromNoTouch->second;
        } else {
            auto obj = GameObject::createWithKey(id);
            if (!obj) return {};
            info = infoFor(obj);
            readHitbox(obj, info);
            return info;
        }
        auto hit = hitboxes->find(id);
        if (hit != hitboxes->end()) {
            info.hitboxKnown = hit->second.hitboxKnown;
            info.hitboxCentred = hit->second.hitboxCentred;
            info.hitboxWidth = hit->second.hitboxWidth;
            info.hitboxHeight = hit->second.hitboxHeight;
        }
        return info;
    };
}

// Saves `levelString` as a new created level with the original's song and
// settings. Returns nullptr if GD couldn't make one.
GJGameLevel* saveAsNewLevel(GJGameLevel* level, std::string const& levelString, std::string const& suffix,
                            std::string const& creditPrefix) {
    auto copy = GameLevelManager::sharedState()->createNewLevel();
    if (!copy) return nullptr;
    copy->m_levelName = layout::copyLevelName(level->m_levelName, suffix);
    // 2.2091 added a compression level argument (data, encrypt, level, key).
    // 6 is zlib's default level.
    copy->m_levelString = ZipUtils::compressString(levelString, false, 6, 0);
    copy->m_audioTrack = level->m_audioTrack;
    copy->m_songID = level->m_songID;
    copy->m_songIDs = level->m_songIDs;
    copy->m_sfxIDs = level->m_sfxIDs;
    copy->m_twoPlayerMode = level->m_twoPlayerMode;
    std::string credit = creditPrefix + std::string(level->m_levelName);
    if (!std::string(level->m_creatorName).empty()) credit += " by " + std::string(level->m_creatorName);
    copy->m_levelDesc = utils::base64::encode(credit, utils::base64::Base64Variant::UrlWithPad);
    LocalLevelManager::sharedState()->save(false); // 2.2091: false = save now, as 2.2081's save() did
    return copy;
}

layout::CopyOptions layoutOptions() {
    auto mod = Mod::get();
    layout::CopyOptions opts;
    opts.dropNoTouch = mod->getSettingValue<bool>("hide-no-touch");
    opts.dropVisualTriggers = mod->getSettingValue<bool>("copy-drop-visual-triggers");
    opts.dropAlphaTriggers = mod->getSettingValue<bool>("copy-drop-alpha-triggers");
    opts.dropUnusedTriggers = mod->getSettingValue<bool>("copy-drop-unused-triggers");
    opts.dropDuplicates = mod->getSettingValue<bool>("copy-drop-duplicates");
    opts.dropGlow = true;
    opts.background = rgb(s_colours.background);
    opts.ground = rgb(s_colours.ground);
    opts.line = rgb(s_colours.line);
    opts.main = rgb(s_colours.main);
    opts.detail = rgb(s_colours.detail);
    opts.hazard = rgb(s_colours.hazard);
    return opts;
}

std::string layoutStatsText(layout::CopyStats const& stats) {
    auto message = fmt::format(
        "Kept <cg>{}</c> of {} objects. Left out {} decoration, {} no-touch/passable, "
        "{} visual triggers, {} unused triggers and {} stacked duplicates.",
        stats.kept, stats.total, stats.droppedDecoration, stats.droppedNoTouch, stats.droppedTriggers,
        stats.droppedUnused, stats.droppedDuplicates
    );
    if (stats.anchors > 0) {
        message += fmt::format(
            "\n{} decoration/no-touch objects stay, hidden, because triggers use their position.",
            stats.anchors
        );
    }
    return message;
}

// Returns a message for the popup.
std::string saveLayoutCopy(PlayLayer* pl) {
    std::string raw;
    if (auto error = readLevel(pl, raw); !error.empty()) return error;

    layout::CopyStats stats;
    auto result = layout::makeLayoutString(raw, classifierFor(pl), layoutOptions(), &stats);
    if (result.empty()) return "Couldn't read this level's data.";

    auto copy = saveAsNewLevel(pl->m_level, result, " layout", "Layout of ");
    if (!copy) return "GD couldn't create a new level.";

    return fmt::format("Saved <cy>{}</c> to your created levels.\n", std::string(copy->m_levelName)) +
        layoutStatsText(stats);
}

// The layout copy, with plain solid blocks merged into as few scaled blocks
// as cover the same hitboxes. Returns a message for the popup.
std::string saveHitboxCopy(PlayLayer* pl) {
    std::string raw;
    if (auto error = readLevel(pl, raw); !error.empty()) return error;

    auto opts = layoutOptions();
    opts.mergeSolids = true;
    opts.maxMergeSize = 30.f * static_cast<float>(Mod::get()->getSettingValue<int64_t>("hitbox-max-size"));

    layout::CopyStats stats;
    auto result = layout::makeLayoutString(raw, classifierFor(pl), opts, &stats);
    if (result.empty()) return "Couldn't read this level's data.";

    auto copy = saveAsNewLevel(pl->m_level, result, " hitbox", "Hitbox copy of ");
    if (!copy) return "GD couldn't create a new level.";

    return fmt::format(
        "Saved <cy>{}</c> to your created levels.\n"
        "Merged <cg>{}</c> solid blocks into <cg>{}</c>.\n",
        std::string(copy->m_levelName), stats.mergedSolids, stats.mergedBlocks
    ) + layoutStatsText(stats);
}

// Returns a message for the popup.
std::string saveLowDetailCopy(PlayLayer* pl) {
    std::string raw;
    if (auto error = readLevel(pl, raw); !error.empty()) return error;

    auto mod = Mod::get();
    layout::DetailOptions opts;
    bool mark = mod->getSettingValue<std::string>("ld-method") == "Mark as High Detail";
    opts.method = mark ? layout::DetailMethod::Mark : layout::DetailMethod::Remove;
    opts.existingHighDetail = mod->getSettingValue<bool>("ld-existing-high-detail");
    opts.hidden = mod->getSettingValue<bool>("ld-hidden");
    opts.duplicates = mod->getSettingValue<bool>("ld-duplicates");
    opts.tiny = mod->getSettingValue<bool>("ld-tiny");
    auto particles = mod->getSettingValue<std::string>("ld-particles");
    opts.particles = particles == "Keep" ? layout::ParticleMode::Keep
        : particles == "Remove"          ? layout::ParticleMode::Remove
                                         : layout::ParticleMode::Reduce;
    opts.shaders = mod->getSettingValue<bool>("ld-shaders");
    opts.noGlow = mod->getSettingValue<bool>("ld-no-glow");
    opts.noObjectParticles = mod->getSettingValue<bool>("ld-no-object-particles");
    opts.noEnterEffects = mod->getSettingValue<bool>("ld-no-enter-effects");

    layout::DetailStats stats;
    auto result = layout::makeLowDetailString(raw, classifierFor(pl), opts, &stats);
    if (result.empty()) return "Couldn't read this level's data.";

    auto copy = saveAsNewLevel(pl->m_level, result, " LDM", "Low detail copy of ");
    if (!copy) return "GD couldn't create a new level.";

    auto message = fmt::format(
        "Saved <cy>{}</c> to your created levels.\n"
        "{} <cg>{}</c> of {} objects: {} already high detail, {} never visible, {} stacked duplicates, "
        "{} tiny, {} particle objects, {} shader triggers.",
        std::string(copy->m_levelName), mark ? "Marked High Detail" : "Left out", stats.lowDetail, stats.total,
        stats.existingHighDetail, stats.hidden, stats.duplicates, stats.tiny, stats.particles, stats.shaders
    );
    if (stats.reducedParticles > 0) {
        message += fmt::format("\nHalved the particles of {} particle objects.", stats.reducedParticles);
    }
    if (stats.protectedAnchors > 0) {
        message += fmt::format(
            "\n{} decoration objects were left alone because triggers use their position.", stats.protectedAnchors
        );
    }
    if (mark) message += "\nTurn on <cg>Low Detail Mode</c> in the level's options to play without them.";
    return message;
}

} // namespace lv

// ---------------------------------------------------------------------------
// Pause menu

class LayoutPopup : public geode::Popup {
protected:
    CCMenuItemToggler* m_toggle = nullptr;

    bool init() {
        if (!Popup::init(300.f, 285.f)) return false;
        this->setTitle("Layout View");

        auto size = m_mainLayer->getContentSize();
        auto menu = CCMenu::create();
        menu->setPosition({0, 0});
        menu->setContentSize(size);
        m_mainLayer->addChild(menu);

        m_toggle = CCMenuItemToggler::createWithStandardSprites(this, menu_selector(LayoutPopup::onToggle), 0.8f);
        m_toggle->toggle(lv::enabledSetting());
        m_toggle->setPosition({size.width / 2 - 70.f, size.height - 62.f});
        menu->addChild(m_toggle);

        auto label = CCLabelBMFont::create("Layout view", "bigFont.fnt");
        label->setScale(0.55f);
        label->setAnchorPoint({0.f, 0.5f});
        label->setPosition({size.width / 2 - 50.f, size.height - 62.f});
        m_mainLayer->addChild(label);

        auto copySprite = ButtonSprite::create("Save layout copy", "goldFont.fnt", "GJ_button_01.png", 0.8f);
        copySprite->setScale(0.85f);
        auto copyButton = CCMenuItemSpriteExtra::create(copySprite, this, menu_selector(LayoutPopup::onCopy));
        copyButton->setPosition({size.width / 2, size.height - 108.f});
        menu->addChild(copyButton);

        auto hint = CCLabelBMFont::create("Saves a new level with only the gameplay objects.", "chatFont.fnt");
        hint->setScale(0.6f);
        hint->setPosition({size.width / 2, size.height - 133.f});
        m_mainLayer->addChild(hint);

        auto detailSprite = ButtonSprite::create("Save low detail copy", "goldFont.fnt", "GJ_button_02.png", 0.8f);
        detailSprite->setScale(0.85f);
        auto detailButton = CCMenuItemSpriteExtra::create(detailSprite, this, menu_selector(LayoutPopup::onLowDetail));
        detailButton->setPosition({size.width / 2, size.height - 163.f});
        menu->addChild(detailButton);

        auto detailHint = CCLabelBMFont::create("Same look, less to draw. See Settings for what it cuts.", "chatFont.fnt");
        detailHint->setScale(0.6f);
        detailHint->setPosition({size.width / 2, size.height - 188.f});
        m_mainLayer->addChild(detailHint);

        auto hitboxSprite = ButtonSprite::create("Save hitbox copy", "goldFont.fnt", "GJ_button_03.png", 0.8f);
        hitboxSprite->setScale(0.85f);
        auto hitboxButton = CCMenuItemSpriteExtra::create(hitboxSprite, this, menu_selector(LayoutPopup::onHitbox));
        hitboxButton->setPosition({size.width / 2, size.height - 218.f});
        menu->addChild(hitboxButton);

        auto hitboxHint = CCLabelBMFont::create("A layout copy with solid blocks merged: fewer objects.", "chatFont.fnt");
        hitboxHint->setScale(0.6f);
        hitboxHint->setPosition({size.width / 2, size.height - 243.f});
        m_mainLayer->addChild(hitboxHint);

        auto settingsSprite = ButtonSprite::create("Settings", "goldFont.fnt", "GJ_button_04.png", 0.8f);
        settingsSprite->setScale(0.7f);
        auto settingsButton = CCMenuItemSpriteExtra::create(settingsSprite, this, menu_selector(LayoutPopup::onSettings));
        settingsButton->setPosition({size.width / 2, 22.f});
        menu->addChild(settingsButton);
        return true;
    }

    void onToggle(CCObject*) {
        // The toggler flips after this callback, so the new state is the
        // opposite of what it reports now.
        bool on = !m_toggle->isToggled();
        Mod::get()->setSettingValue<bool>("enabled", on);
    }

    void onCopy(CCObject*) {
        auto message = lv::saveLayoutCopy(PlayLayer::get());
        FLAlertLayer::create("Layout copy", message, "OK")->show();
    }

    void onLowDetail(CCObject*) {
        auto message = lv::saveLowDetailCopy(PlayLayer::get());
        FLAlertLayer::create(nullptr, "Low detail copy", message, "OK", nullptr, 360.f)->show();
    }

    void onHitbox(CCObject*) {
        auto message = lv::saveHitboxCopy(PlayLayer::get());
        FLAlertLayer::create(nullptr, "Hitbox copy", message, "OK", nullptr, 360.f)->show();
    }

    void onSettings(CCObject*) {
        geode::openSettingsPopup(Mod::get());
    }

public:
    static LayoutPopup* create() {
        auto ret = new LayoutPopup();
        if (ret->init()) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

class $modify(LVPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();

        auto sprite = CircleButtonSprite::create(
            CCLabelBMFont::create("LV", "bigFont.fnt"), CircleBaseColor::Gray, CircleBaseSize::Small
        );
        auto button = CCMenuItemSpriteExtra::create(sprite, this, menu_selector(LVPauseLayer::onLayoutView));
        button->setID("layout-view-button"_spr);

        if (auto menu = this->getChildByID("right-button-menu")) {
            menu->addChild(button);
            menu->updateLayout();
        } else {
            auto fallback = CCMenu::create();
            fallback->setID("layout-view-menu"_spr);
            auto win = CCDirector::get()->getWinSize();
            fallback->setPosition({win.width - 30.f, win.height / 2});
            fallback->addChild(button);
            this->addChild(fallback);
        }
    }

    void onLayoutView(CCObject*) {
        if (auto popup = LayoutPopup::create()) popup->show();
    }
};

// ---------------------------------------------------------------------------
// Settings and keybind

$on_mod(Loaded) {
    lv::loadSettings();

    listenForSettingChanges<bool>("enabled", [](bool on) {
        if (auto pl = PlayLayer::get()) lv::apply(pl, on);
    });

    // Colour and visibility settings changed from the pause menu apply
    // straight away.
    listenForAllSettingChanges([](std::string_view key, std::shared_ptr<SettingV3>) {
        if (key == "enabled") return;
        lv::loadSettings();
        if (auto pl = PlayLayer::get(); pl && lv::s_on && lv::s_layer == pl) lv::apply(pl, true);
    });

    listenForKeybindSettingPresses("toggle-key", [](Keybind const&, bool down, bool repeat, double) {
        if (!down || repeat || !PlayLayer::get()) return false;
        lv::toggle();
        return true;
    });
}
