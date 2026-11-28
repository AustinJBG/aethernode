#include "playback.h"

#include <ArduinoJson.h>

#include <algorithm>
#include <cmath>

namespace aether {

// ---- show JSON -------------------------------------------------------------------------------
// {"powerUpScene":1,
//  "scenes":[{"id":1,"name":"Warm","fade":2,"curve":"s","lights":[[1,255,255,120,40,0],...]}],
//  "cues":[{"scene":1,"name":"Walk-in","fade":-1,"delay":0,"follow":false,"followWait":0}]}
// Times are seconds in JSON (fade -1 = the scene's own); lights are [id, dim, r, g, b, w].

namespace {

uint32_t secToMs(double s) { return static_cast<uint32_t>(std::lround(s * 1000.0)); }
double msToSec(uint32_t ms) { return std::round(ms / 100.0) / 10.0; }

bool readSeconds(JsonVariantConst v, double lo, double hi, double dflt, double &out) {
  if (v.isNull()) return out = dflt, true;
  if (!v.is<double>()) return false;
  out = v.as<double>();
  return out >= lo && out <= hi;
}

uint8_t lerp8(uint8_t a, uint8_t b, float t) {
  return static_cast<uint8_t>(std::lround(a + (static_cast<float>(b) - a) * t));
}

}  // namespace

std::string showToJson(const Show &show) {
  JsonDocument d;
  d["powerUpScene"] = show.powerUpScene;
  JsonArray sc = d["scenes"].to<JsonArray>();
  for (const Scene &s : show.scenes) {
    JsonObject o = sc.add<JsonObject>();
    o["id"] = s.id;
    o["name"] = s.name;
    o["fade"] = msToSec(s.fadeMs);
    o["curve"] = s.curve == FadeCurve::Linear ? "linear" : "s";
    JsonArray ls = o["lights"].to<JsonArray>();
    for (const SceneLight &l : s.lights) {
      JsonArray a = ls.add<JsonArray>();
      a.add(l.lightId), a.add(l.v.dim), a.add(l.v.r), a.add(l.v.g), a.add(l.v.b), a.add(l.v.w);
    }
  }
  JsonArray cs = d["cues"].to<JsonArray>();
  for (const Cue &c : show.cues) {
    JsonObject o = cs.add<JsonObject>();
    o["scene"] = c.sceneId;
    o["name"] = c.name;
    o["fade"] = c.fadeMs < 0 ? -1.0 : msToSec(static_cast<uint32_t>(c.fadeMs));
    o["delay"] = msToSec(c.delayMs);
    o["follow"] = c.follow;
    o["followWait"] = msToSec(c.followMs);
  }
  std::string out;
  serializeJson(d, out);
  return out;
}

bool showFromJson(const std::string &json, Show &show, std::string &err) {
  JsonDocument d;
  if (deserializeJson(d, json) != DeserializationError::Ok || !d.is<JsonObjectConst>()) return err = "not valid JSON", false;
  JsonObjectConst o = d.as<JsonObjectConst>();
  Show n;

  JsonVariantConst sc = o["scenes"];
  if (!sc.isNull()) {
    if (!sc.is<JsonArrayConst>()) return err = "scenes must be a list", false;
    for (JsonVariantConst e : sc.as<JsonArrayConst>()) {
      if (!e.is<JsonObjectConst>()) return err = "each scene must be an object", false;
      JsonObjectConst so = e.as<JsonObjectConst>();
      Scene s;
      if (!so["id"].is<long>() || so["id"].as<long>() < 1 || so["id"].as<long>() > 999)
        return err = "scene id must be 1-999", false;
      s.id = static_cast<uint16_t>(so["id"].as<long>());
      if (findScene(n, s.id)) return err = "scene " + std::to_string(s.id) + " is listed twice", false;
      s.name = so["name"] | "";
      if (s.name.size() > 32) return err = "scene name is longer than 32 characters", false;
      double fade;
      if (!readSeconds(so["fade"], 0, 600, 2, fade)) return err = "scene fade must be 0-600 s", false;
      s.fadeMs = secToMs(fade);
      const std::string curve = so["curve"] | "s";
      if (curve == "linear") s.curve = FadeCurve::Linear;
      else if (curve == "s") s.curve = FadeCurve::SCurve;
      else return err = "curve must be linear or s", false;
      JsonVariantConst ls = so["lights"];
      if (!ls.isNull()) {
        if (!ls.is<JsonArrayConst>()) return err = "scene lights must be a list", false;
        for (JsonVariantConst le : ls.as<JsonArrayConst>()) {
          JsonArrayConst a = le.as<JsonArrayConst>();
          if (a.isNull() || a.size() != 6) return err = "each scene light is [id, dim, r, g, b, w]", false;
          long v[6];
          for (size_t i = 0; i < 6; i++) {
            if (!a[i].is<long>()) return err = "scene light values must be numbers", false;
            v[i] = a[i].as<long>();
            if (v[i] < (i == 0 ? 1 : 0) || v[i] > 255) return err = "scene light values must be 0-255 (id 1-255)", false;
          }
          SceneLight l;
          l.lightId = static_cast<uint8_t>(v[0]);
          for (const SceneLight &x : s.lights)
            if (x.lightId == l.lightId) return err = "a light is listed twice in a scene", false;
          l.v.dim = static_cast<uint8_t>(v[1]), l.v.r = static_cast<uint8_t>(v[2]), l.v.g = static_cast<uint8_t>(v[3]);
          l.v.b = static_cast<uint8_t>(v[4]), l.v.w = static_cast<uint8_t>(v[5]);
          s.lights.push_back(l);
        }
      }
      n.scenes.push_back(s);
      if (n.scenes.size() > Playback::kMaxScenes) return err = "too many scenes", false;
    }
  }

  JsonVariantConst cs = o["cues"];
  if (!cs.isNull()) {
    if (!cs.is<JsonArrayConst>()) return err = "cues must be a list", false;
    for (JsonVariantConst e : cs.as<JsonArrayConst>()) {
      if (!e.is<JsonObjectConst>()) return err = "each cue must be an object", false;
      JsonObjectConst co = e.as<JsonObjectConst>();
      Cue c;
      if (!co["scene"].is<long>() || !findScene(n, static_cast<uint16_t>(co["scene"].as<long>())))
        return err = "each cue needs a scene that exists", false;
      c.sceneId = static_cast<uint16_t>(co["scene"].as<long>());
      c.name = co["name"] | "";
      if (c.name.size() > 32) return err = "cue name is longer than 32 characters", false;
      double fade, delay, wait;
      if (!readSeconds(co["fade"], -1, 600, -1, fade) || (fade < 0 && fade != -1))
        return err = "cue fade must be 0-600 s (or -1 for the scene's)", false;
      c.fadeMs = fade < 0 ? -1 : static_cast<int32_t>(secToMs(fade));
      if (!readSeconds(co["delay"], 0, 600, 0, delay)) return err = "cue delay must be 0-600 s", false;
      c.delayMs = secToMs(delay);
      c.follow = co["follow"] | false;
      if (!readSeconds(co["followWait"], 0, 600, 0, wait)) return err = "follow wait must be 0-600 s", false;
      c.followMs = secToMs(wait);
      n.cues.push_back(c);
      if (n.cues.size() > Playback::kMaxCues) return err = "too many cues", false;
    }
  }

  const long pu = o["powerUpScene"] | 0L;
  if (pu != 0 && !findScene(n, static_cast<uint16_t>(pu))) return err = "power-up scene doesn't exist", false;
  n.powerUpScene = static_cast<uint16_t>(pu);
  show = n;
  return true;
}

const Scene *findScene(const Show &show, uint16_t id) {
  for (const Scene &s : show.scenes)
    if (s.id == id) return &s;
  return nullptr;
}

uint16_t nextSceneId(const Show &show) {
  for (uint16_t id = 1; id <= 999; id++)
    if (!findScene(show, id)) return id;
  return 0;
}

// ---- playback --------------------------------------------------------------------------------

FixtureValues Playback::currentOutput(uint8_t lightId) const {
  const int i = patch_.indexOfLight(lightId);
  if (i < 0 || static_cast<size_t>(i) >= merger_.fixtureCount()) return FixtureValues();
  return merger_.merged(static_cast<size_t>(i));  // before grand master: it's applied after
}

void Playback::fadeTo(uint8_t id, const FixtureValues &v, uint32_t ms, FadeCurve c) {
  if (id == 0) return;
  LightState &s = st_[id];
  s.from = s.active ? s.cur : currentOutput(id);  // fade from what the light shows now
  s.to = v;
  s.start = clock_.millis();
  s.dur = ms;
  s.curve = c;
  s.active = true;
  if (ms == 0) s.cur = v;
}

bool Playback::setLight(uint8_t lightId, const FixtureValues &v, uint32_t fadeMs) {
  if (patch_.indexOfLight(lightId) < 0) return false;
  fadeTo(lightId, v, fadeMs, FadeCurve::Linear);
  return true;
}

void Playback::setAll(const FixtureValues &v, uint32_t fadeMs) {
  for (size_t i = 0; i < patch_.size(); i++) fadeTo(patch_[i].lightId, v, fadeMs, FadeCurve::Linear);
}

bool Playback::goScene(uint16_t id, int32_t fadeMs) {
  const Scene *s = findScene(show_, id);
  if (!s) return false;
  const uint32_t ms = fadeMs < 0 ? s->fadeMs : static_cast<uint32_t>(fadeMs);
  for (const SceneLight &l : s->lights) fadeTo(l.lightId, l.v, ms, s->curve);
  return true;
}

uint16_t Playback::record(const std::string &name, uint32_t fadeMs, uint16_t id) {
  Scene s;
  for (size_t i = 0; i < patch_.size() && i < merger_.fixtureCount(); i++) {
    SceneLight l;
    l.lightId = patch_[i].lightId;
    l.v = merger_.merged(i);  // the look itself, not dimmed by the grand master
    s.lights.push_back(l);
  }
  s.fadeMs = fadeMs;
  for (Scene &existing : show_.scenes)
    if (id && existing.id == id) {
      existing.lights = s.lights;
      existing.fadeMs = fadeMs;
      if (!name.empty()) existing.name = name;
      return id;
    }
  if (show_.scenes.size() >= kMaxScenes) return 0;
  s.id = id ? id : nextSceneId(show_);
  if (!s.id) return 0;
  s.name = name.empty() ? "Scene " + std::to_string(s.id) : name;
  show_.scenes.push_back(s);
  return s.id;
}

bool Playback::deleteScene(uint16_t id) {
  auto it = std::find_if(show_.scenes.begin(), show_.scenes.end(), [&](const Scene &s) { return s.id == id; });
  if (it == show_.scenes.end()) return false;
  show_.scenes.erase(it);
  const size_t before = show_.cues.size();
  show_.cues.erase(std::remove_if(show_.cues.begin(), show_.cues.end(), [&](const Cue &c) { return c.sceneId == id; }),
                   show_.cues.end());
  if (show_.cues.size() != before) cue_ = -1, pendingCue_ = -1, followArmed_ = false;
  if (show_.powerUpScene == id) show_.powerUpScene = 0;
  return true;
}

void Playback::applyCue(size_t index) {
  const Cue &c = show_.cues[index];
  const Scene *s = findScene(show_, c.sceneId);
  const uint32_t ms = c.fadeMs >= 0 ? static_cast<uint32_t>(c.fadeMs) : (s ? s->fadeMs : 0);
  if (s)
    for (const SceneLight &l : s->lights) fadeTo(l.lightId, l.v, ms, s->curve);
  cueFadeEnd_ = clock_.millis() + ms + c.followMs;
  followArmed_ = c.follow;
}

void Playback::startCue(size_t index) {
  cue_ = static_cast<int>(index);
  followArmed_ = false;
  const Cue &c = show_.cues[index];
  if (c.delayMs) {
    pendingCue_ = static_cast<int>(index);
    pendingAt_ = clock_.millis() + c.delayMs;
  } else {
    pendingCue_ = -1;
    applyCue(index);
  }
}

bool Playback::cueGo() {
  const size_t next = static_cast<size_t>(cue_ + 1);
  if (next >= show_.cues.size()) return false;
  startCue(next);
  return true;
}

bool Playback::cueBack() {
  if (cue_ <= 0 || static_cast<size_t>(cue_) > show_.cues.size()) return false;
  cue_--;
  pendingCue_ = -1;
  applyCue(static_cast<size_t>(cue_));
  followArmed_ = false;  // going back never runs forward on its own
  return true;
}

bool Playback::cueGoTo(size_t index) {
  if (index >= show_.cues.size()) return false;
  startCue(index);
  return true;
}

void Playback::release() {
  for (LightState &s : st_) s.active = false;
  merger_.releaseAll(SourceKind::Playback);
  cue_ = -1;
  pendingCue_ = -1;
  followArmed_ = false;
}

bool Playback::fading() const {
  const uint32_t now = clock_.millis();
  for (const LightState &s : st_)
    if (s.active && s.dur && now - s.start < s.dur) return true;
  return false;
}

void Playback::tick() {
  const uint32_t now = clock_.millis();
  if (pendingCue_ >= 0 && static_cast<int32_t>(now - pendingAt_) >= 0) {
    const size_t i = static_cast<size_t>(pendingCue_);
    pendingCue_ = -1;
    if (i < show_.cues.size()) applyCue(i);
  }
  if (followArmed_ && static_cast<int32_t>(now - cueFadeEnd_) >= 0) {
    followArmed_ = false;
    cueGo();
  }

  for (int id = 1; id < 256; id++) {
    LightState &s = st_[id];
    if (!s.active) continue;
    if (s.dur && now - s.start < s.dur) {
      float t = static_cast<float>(now - s.start) / static_cast<float>(s.dur);
      if (s.curve == FadeCurve::SCurve) t = t * t * (3.0f - 2.0f * t);
      s.cur.dim = lerp8(s.from.dim, s.to.dim, t);
      s.cur.r = lerp8(s.from.r, s.to.r, t);
      s.cur.g = lerp8(s.from.g, s.to.g, t);
      s.cur.b = lerp8(s.from.b, s.to.b, t);
      s.cur.w = lerp8(s.from.w, s.to.w, t);
    } else {
      s.cur = s.to;
    }
    const int i = patch_.indexOfLight(static_cast<uint8_t>(id));
    if (i >= 0) merger_.setDirect(SourceKind::Playback, static_cast<size_t>(i), s.cur);
  }
}

}  // namespace aether
