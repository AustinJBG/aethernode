#include "playback.h"

#include "capacity.h"
#include "json_alloc.h"

#include <ArduinoJson.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace aether {

namespace {
// Shows something: a level and a colour or white (a dark look never wakes a sleeping light)
bool lit(const FixtureValues &v) { return v.dim && (v.r || v.g || v.b || v.w); }
}  // namespace

// ---- show JSON -------------------------------------------------------------------------------
// {"powerUpScene":1,
//  "scenes":[{"id":1,"name":"Warm","fade":2,"curve":"s","lights":[[1,255,255,120,40,0],...]}],
//  "lists":[{"id":1,"name":"Main",
//            "cues":[{"scene":1,"name":"Walk-in","fade":-1,"delay":0,"follow":false,"followWait":0}]}]}
// Times are seconds in JSON (fade -1 = the scene's own); lights are [id, dim, r, g, b, w].
// A top-level "cues" (before 0.5.0) reads as list 1, "Main".
// "schedule":[{"on":true,"name":"Doors","time":"18:30","days":127,"do":"look","look":2,"fade":-1}]
// do: look (look, fade), go (list), cue (list, cue) or release; days: bit 0 = Sunday.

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

void clipUtf8(std::string &s, size_t maxBytes) {
  if (s.size() <= maxBytes) return;
  size_t n = maxBytes;
  while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) n--;  // not inside a character
  s.resize(n);
}

std::string showToJson(const Show &show) {
  JsonDocument d(jsonAllocator());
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
      if (l.v.ct || l.v.gm || l.v.fx) a.add(l.v.ct), a.add(l.v.gm);  // only lights that use them
      if (l.v.fx) a.add(l.v.fxEffect()), a.add(fxRateOfStep(l.v.fxStep()));
    }
  }
  static const char *const kDo[] = {"look", "go", "cue", "release"};
  JsonArray sch = d["schedule"].to<JsonArray>();
  for (const ScheduleEvent &e : show.schedule) {
    JsonObject o = sch.add<JsonObject>();
    o["on"] = e.on;
    o["name"] = e.name;
    char t[12];  // ("HH:MM"; room for any number, so the compiler can see nothing is cut)
    snprintf(t, sizeof(t), "%02u:%02u", static_cast<unsigned>(e.minute / 60), static_cast<unsigned>(e.minute % 60));
    o["time"] = t;
    o["days"] = e.days;
    o["do"] = kDo[static_cast<int>(e.act)];
    if (e.act == ScheduleEvent::Do::Look) {
      o["look"] = e.look;
      o["fade"] = e.fadeMs < 0 ? -1.0 : msToSec(static_cast<uint32_t>(e.fadeMs));
    }
    if (e.act == ScheduleEvent::Do::Go || e.act == ScheduleEvent::Do::Cue) o["list"] = e.list;
    if (e.act == ScheduleEvent::Do::Cue) o["cue"] = e.cue;
  }
  JsonArray lists = d["lists"].to<JsonArray>();
  for (const CueList &l : show.lists) {
    JsonObject lo = lists.add<JsonObject>();
    lo["id"] = l.id;
    lo["name"] = l.name;
    JsonArray cs = lo["cues"].to<JsonArray>();
    for (const Cue &c : l.cues) {
      JsonObject o = cs.add<JsonObject>();
      o["scene"] = c.sceneId;
      o["name"] = c.name;
      o["fade"] = c.fadeMs < 0 ? -1.0 : msToSec(static_cast<uint32_t>(c.fadeMs));
      o["delay"] = msToSec(c.delayMs);
      o["follow"] = c.follow;
      o["followWait"] = msToSec(c.followMs);
    }
  }
  return jsonText(d);  // "": out of memory (part of the show would be missing, or no room for the text)
}

bool showFromJson(const std::string &json, Show &show, std::string &err) { return showFromJson(json.data(), json.size(), show, err); }

bool showFromJson(const char *json, size_t len, Show &show, std::string &err) {
  JsonDocument d(jsonAllocator());
  const DeserializationError de = deserializeJson(d, json, len);
  if (de == DeserializationError::NoMemory) return err = "not enough memory to read it", false;
  if (de != DeserializationError::Ok || !d.is<JsonObjectConst>()) return err = "not valid JSON", false;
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
      clipUtf8(s.name);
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
          if (a.isNull() || (a.size() != 6 && a.size() != 8 && a.size() != 10))
            return err = "each scene light is [id, dim, r, g, b, w], [... ct, gm] or [... ct, gm, fx, fxRate]", false;
          long v[10] = {0};
          for (size_t i = 0; i < a.size(); i++) {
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
          l.v.ct = static_cast<uint8_t>(v[6]), l.v.gm = static_cast<uint8_t>(v[7]);
          if (v[8] > kFxCount) return err = "a scene light's fx must be 0-15", false;
          l.v.setFx(static_cast<uint8_t>(v[8]), fxStepOfRate(static_cast<uint8_t>(v[9])));
          s.lights.push_back(l);
        }
      }
      n.scenes.push_back(s);
      if (n.scenes.size() > Playback::kMaxScenes) return err = "too many scenes", false;
    }
  }

  size_t total = 0;
  auto readCues = [&](JsonVariantConst cs, std::vector<Cue> &out) -> bool {
    if (cs.isNull()) return true;
    if (!cs.is<JsonArrayConst>()) return err = "cues must be a list", false;
    for (JsonVariantConst e : cs.as<JsonArrayConst>()) {
      if (!e.is<JsonObjectConst>()) return err = "each cue must be an object", false;
      JsonObjectConst co = e.as<JsonObjectConst>();
      Cue c;
      if (!co["scene"].is<long>() || !findScene(n, static_cast<uint16_t>(co["scene"].as<long>())))
        return err = "each cue needs a scene that exists", false;
      c.sceneId = static_cast<uint16_t>(co["scene"].as<long>());
      c.name = co["name"] | "";
      clipUtf8(c.name);
      double fade, delay, wait;
      if (!readSeconds(co["fade"], -1, 600, -1, fade) || (fade < 0 && fade != -1))
        return err = "cue fade must be 0-600 s (or -1 for the scene's)", false;
      c.fadeMs = fade < 0 ? -1 : static_cast<int32_t>(secToMs(fade));
      if (!readSeconds(co["delay"], 0, 600, 0, delay)) return err = "cue delay must be 0-600 s", false;
      c.delayMs = secToMs(delay);
      c.follow = co["follow"] | false;
      if (!readSeconds(co["followWait"], 0, 600, 0, wait)) return err = "follow wait must be 0-600 s", false;
      c.followMs = secToMs(wait);
      out.push_back(c);
      if (++total > Playback::kMaxCues) return err = "too many cues", false;
    }
    return true;
  };

  JsonVariantConst ls = o["lists"];
  if (!ls.isNull()) {
    if (!ls.is<JsonArrayConst>() || ls.as<JsonArrayConst>().size() == 0) return err = "lists must be a list of cue lists", false;
    n.lists.clear();
    for (JsonVariantConst e : ls.as<JsonArrayConst>()) {
      if (!e.is<JsonObjectConst>()) return err = "each cue list must be an object", false;
      JsonObjectConst lo = e.as<JsonObjectConst>();
      CueList l;
      if (!lo["id"].is<long>() || lo["id"].as<long>() < 1 || lo["id"].as<long>() > static_cast<long>(Playback::kMaxLists))
        return err = "cue list id must be 1-8", false;
      l.id = static_cast<uint8_t>(lo["id"].as<long>());
      if (findList(n, l.id)) return err = "cue list " + std::to_string(l.id) + " is listed twice", false;
      l.name = lo["name"] | "";
      clipUtf8(l.name);
      if (l.name.empty()) l.name = l.id == 1 ? "Main" : "List " + std::to_string(l.id);
      if (!readCues(lo["cues"], l.cues)) return false;
      n.lists.push_back(l);
    }
  } else if (!readCues(o["cues"], n.lists[0].cues)) {
    return false;
  }

  JsonVariantConst sch = o["schedule"];
  if (!sch.isNull()) {
    if (!sch.is<JsonArrayConst>()) return err = "schedule must be a list", false;
    for (JsonVariantConst ev : sch.as<JsonArrayConst>()) {
      if (!ev.is<JsonObjectConst>()) return err = "each schedule event must be an object", false;
      JsonObjectConst eo = ev.as<JsonObjectConst>();
      ScheduleEvent e;
      e.on = eo["on"] | true;
      e.name = eo["name"] | "";
      clipUtf8(e.name);
      const std::string t = eo["time"] | "";
      unsigned hh = 0, mm = 0;
      char extra = 0;
      if (t.size() < 4 || t.size() > 5 || std::sscanf(t.c_str(), "%u:%u%c", &hh, &mm, &extra) != 2 || hh > 23 || mm > 59)
        return err = "schedule time must be HH:MM (24 hour)", false;
      e.minute = static_cast<uint16_t>(hh * 60 + mm);
      const long days = eo["days"] | 127L;
      if (days < 0 || days > 127) return err = "schedule days must be 0-127", false;
      e.days = static_cast<uint8_t>(days);
      const std::string act = eo["do"] | "look";
      if (act == "look") e.act = ScheduleEvent::Do::Look;
      else if (act == "go") e.act = ScheduleEvent::Do::Go;
      else if (act == "cue") e.act = ScheduleEvent::Do::Cue;
      else if (act == "release") e.act = ScheduleEvent::Do::Release;
      else return err = "schedule do must be look, go, cue or release", false;
      if (e.act == ScheduleEvent::Do::Look) {
        const long look = eo["look"] | 0L;
        if (!findScene(n, static_cast<uint16_t>(look))) return err = "a schedule event's look doesn't exist", false;
        e.look = static_cast<uint16_t>(look);
        double fade;
        if (!readSeconds(eo["fade"], -1, 600, -1, fade) || (fade < 0 && fade != -1)) return err = "schedule fade must be 0-600 s", false;
        e.fadeMs = fade < 0 ? -1 : static_cast<int32_t>(secToMs(fade));
      }
      if (e.act == ScheduleEvent::Do::Go || e.act == ScheduleEvent::Do::Cue) {
        const long l = eo["list"] | 1L;
        if (l < 1 || l > 8 || !findList(n, static_cast<uint8_t>(l))) return err = "a schedule event's cue list doesn't exist", false;
        e.list = static_cast<uint8_t>(l);
      }
      if (e.act == ScheduleEvent::Do::Cue) {
        const long c = eo["cue"] | 1L;
        if (c < 1 || c > static_cast<long>(Playback::kMaxCues)) return err = "schedule cue must be 1-100", false;
        e.cue = static_cast<uint16_t>(c);
      }
      n.schedule.push_back(e);
      if (n.schedule.size() > Playback::kMaxEvents) return err = "32 schedule events at most", false;
    }
  }

  const long pu = o["powerUpScene"] | 0L;
  if (pu != 0 && !findScene(n, static_cast<uint16_t>(pu))) return err = "power-up scene doesn't exist", false;
  n.powerUpScene = static_cast<uint16_t>(pu);
  show = std::move(n);
  return true;
}

const Scene *findScene(const Show &show, uint16_t id) {
  for (const Scene &s : show.scenes)
    if (s.id == id) return &s;
  return nullptr;
}

const CueList *findList(const Show &show, uint8_t id) {
  for (const CueList &l : show.lists)
    if (l.id == id) return &l;
  return nullptr;
}

size_t cueCount(const Show &show) {
  size_t n = 0;
  for (const CueList &l : show.lists) n += l.cues.size();
  return n;
}

bool scheduleDue(const ScheduleEvent &e, int weekday, int minuteOfDay) {
  return e.on && weekday >= 0 && weekday < 7 && (e.days >> weekday & 1) && e.minute == minuteOfDay;
}

int scheduleDay(int year, int yday) {
  const int y = year + 1899;  // the years before this one
  return y * 365 + y / 4 - y / 100 + y / 400 + yday;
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

void Playback::fadeTo(uint8_t id, const FixtureValues &v, uint32_t ms, FadeCurve c, uint16_t owner) {
  if (id == 0) return;
  LightState &s = st_[id];
  s.from = s.active ? s.cur : currentOutput(id);  // fade from what the light shows now
  s.to = v;
  s.start = clock_.millis();
  s.setDur(ms);
  s.scurve = c == FadeCurve::SCurve;
  s.active = true;
  s.releasing = s.ending = false;
  owner_[id] = owner;
  if (ms == 0) s.cur = v;
}

void Playback::releaseOwned(uint16_t owner, uint32_t ms) {
  if (!owner) return;
  const uint32_t now = clock_.millis();
  for (int id = 1; id < 256; id++) {
    if (owner_[id] != owner) continue;
    owner_[id] = 0;
    LightState *sp = st_.find(static_cast<uint8_t>(id));
    if (!sp || !sp->active || sp->releasing) continue;
    LightState &s = *sp;
    s.from = s.cur;
    s.to = s.cur;  // the colour stays while the intensity goes out
    s.to.dim = 0;  // (an effect keeps running as it fades)
    s.start = now;
    s.setDur(ms);
    s.scurve = false;
    s.releasing = true;
    s.ending = false;
    if (ms == 0) s.cur = s.to;
  }
}

bool Playback::releaseScene(uint16_t id, int32_t fadeMs) {
  const Scene *s = findScene(show_, id);
  if (!s) return false;
  releaseOwned(id, fadeMs < 0 ? s->fadeMs : static_cast<uint32_t>(fadeMs));
  if (scene_ == id) scene_ = 0;
  return true;
}

bool Playback::releaseList(uint8_t list, int32_t fadeMs) {
  ListState *st = state(list);
  const std::vector<Cue> *cs = cues(list);
  if (!st || !cs) return false;
  uint32_t ms = 0;
  if (fadeMs >= 0) ms = static_cast<uint32_t>(fadeMs);
  else if (st->cue >= 0 && static_cast<size_t>(st->cue) < cs->size()) {
    const Cue &c = (*cs)[static_cast<size_t>(st->cue)];
    const Scene *s = findScene(show_, c.sceneId);
    ms = c.fadeMs >= 0 ? static_cast<uint32_t>(c.fadeMs) : (s ? s->fadeMs : 0);
  }
  releaseOwned(static_cast<uint16_t>(kListOwner | list), ms);
  *st = ListState();
  return true;
}

Playback::Renumber Playback::renumberScene(uint16_t from, uint16_t to) {
  if (to < 1 || to > 999) return Renumber::Bad;
  Scene *s = nullptr;
  for (Scene &x : show_.scenes)
    if (x.id == from) s = &x;
  if (!s) return Renumber::NoScene;
  if (from == to) return Renumber::Done;
  if (findScene(show_, to)) return Renumber::Taken;
  s->id = to;
  for (CueList &l : show_.lists)
    for (Cue &c : l.cues)
      if (c.sceneId == from) c.sceneId = to;
  for (ScheduleEvent &e : show_.schedule)
    if (e.act == ScheduleEvent::Do::Look && e.look == from) e.look = to;
  if (show_.powerUpScene == from) show_.powerUpScene = to;
  if (editing_ == from) editing_ = to;
  if (scene_ == from) scene_ = to;
  for (ListState &l : lists_)
    if (l.cueScene == from) l.cueScene = to;
  for (uint16_t &o : owner_)
    if (o == from) o = to;
  std::sort(show_.scenes.begin(), show_.scenes.end(), [](const Scene &a, const Scene &b) { return a.id < b.id; });
  return Renumber::Done;
}

// ---- the programmer ----------------------------------------------------------------------------

void Playback::progTo(uint8_t id, const FixtureValues &v, uint32_t ms) {
  if (id == 0) return;
  LightState &s = prog_[id];
  s.from = s.active ? s.cur : st_[id].active ? st_[id].cur : currentOutput(id);
  s.to = v;
  s.start = clock_.millis();
  s.setDur(ms);
  s.scurve = 0;
  s.releasing = s.ending = false;
  s.active = true;
  if (ms == 0) s.cur = v;
  if (onWake && lit(v)) onWake(id);
}

void Playback::progRelease(uint8_t id, uint32_t ms) {
  // (find, not []: Clear asks for every light ID, and [] made an entry for each of the 255,
  // about 10 KB, more than the table the per-light container replaced)
  LightState *sp = prog_.find(id);
  if (!sp || !sp->active || sp->releasing) return;
  LightState &s = *sp;
  s.from = s.cur;
  s.start = clock_.millis();
  s.setDur(ms);
  s.releasing = true;
  s.ending = false;
  if (ms == 0) {
    s.active = s.releasing = false;
    const int i = patch_.indexOfLight(id);
    const LightState *look = st_.find(id);
    if (!(look && look->active) && i >= 0) merger_.releaseDirect(SourceKind::Playback, static_cast<size_t>(i));
  }
}

bool Playback::setLight(uint8_t lightId, const FixtureValues &v, uint32_t fadeMs) {
  if (patch_.indexOfLight(lightId) < 0) return false;
  progTo(lightId, v, fadeMs);
  return true;
}

void Playback::setAll(const FixtureValues &v, uint32_t fadeMs) {
  for (size_t i = 0; i < patch_.size(); i++) progTo(patch_[i].lightId, v, fadeMs);
}

void Playback::clearProgrammer(uint32_t fadeMs) {
  for (int id = 1; id < 256; id++) progRelease(static_cast<uint8_t>(id), fadeMs);
  editing_ = 0;
}

void Playback::clearProgrammer(const std::vector<uint8_t> &ids, uint32_t fadeMs) {
  for (uint8_t id : ids) progRelease(id, fadeMs);
  if (!programmerCount()) editing_ = 0;
}

size_t Playback::programmerCount() const {
  size_t n = 0;
  for (int id = 1; id < 256; id++) n += inProgrammer(static_cast<uint8_t>(id));
  return n;
}

bool Playback::editScene(uint16_t id, uint32_t fadeMs) {
  const Scene *s = findScene(show_, id);
  if (!s) return false;
  clearProgrammer(0);
  for (const SceneLight &l : s->lights)
    if (patch_.indexOfLight(l.lightId) >= 0) progTo(l.lightId, l.v, fadeMs);
  editing_ = id;
  return true;
}

bool Playback::updateScene(uint16_t id) {
  refusal_.clear();
  if (!id) id = editing_;
  Scene *s = nullptr;
  for (Scene &x : show_.scenes)
    if (x.id == id) s = &x;
  if (!s) return false;
  {
    // what it grows by: the lights it hasn't got, and the ones that gain white or an effect
    const size_t was = capacity::showBytes(show_);
    size_t now = was;
    for (int lid = 1; lid < 256; lid++) {
      if (!inProgrammer(static_cast<uint8_t>(lid))) continue;
      const SceneLight next{static_cast<uint8_t>(lid), prog_[lid].to};
      size_t had = 0;
      for (const SceneLight &l : s->lights)
        if (l.lightId == lid) had = capacity::sceneLightBytes(l);
      now = now - had + capacity::sceneLightBytes(next);
    }
    if (!grows(was, now)) return false;
  }
  for (int lid = 1; lid < 256; lid++) {
    if (!inProgrammer(static_cast<uint8_t>(lid))) continue;
    const FixtureValues &v = prog_[lid].to;
    bool found = false;
    for (SceneLight &l : s->lights)
      if (l.lightId == lid) l.v = v, found = true;
    if (!found) s->lights.push_back(SceneLight{static_cast<uint8_t>(lid), v});
  }
  // The programmer's lights take their new values under it at once, so clearing it changes nothing
  // on stage. Only those: the look's other lights stay as the stage has them (A-144: updating a
  // look by id that wasn't on stage snapped all of its lights on).
  for (int lid = 1; lid < 256; lid++)
    if (inProgrammer(static_cast<uint8_t>(lid))) fadeTo(static_cast<uint8_t>(lid), prog_[lid].to, 0, s->curve, s->id);
  clearProgrammer(0);
  return true;
}

void Playback::cancelEdit(uint32_t fadeMs) { clearProgrammer(fadeMs); }

bool Playback::goScene(uint16_t id, int32_t fadeMs) {
  const Scene *s = findScene(show_, id);
  if (!s) return false;
  const uint32_t ms = fadeMs < 0 ? s->fadeMs : static_cast<uint32_t>(fadeMs);
  for (const SceneLight &l : s->lights) {
    fadeTo(l.lightId, l.v, ms, s->curve, id);
    if (onWake && lit(l.v)) onWake(l.lightId);
    if (onFire && fxOneShot(l.v.fxEffect())) onFire(l.lightId);
  }
  scene_ = id;
  sceneAt_ = clock_.millis() + ms;
  return true;
}

namespace {
uint32_t leftOf(uint32_t at, uint32_t now) { return static_cast<int32_t>(at - now) > 0 ? at - now : 0; }
}  // namespace

uint16_t Playback::fadingScene(uint32_t &leftMs) const {
  leftMs = leftOf(sceneAt_, clock_.millis());
  return leftMs && findScene(show_, scene_) ? scene_ : 0;
}

void Playback::resumeScene(uint16_t id, uint32_t leftMs) {
  const Scene *s = findScene(show_, id);
  if (!s) return;
  for (const SceneLight &l : s->lights) fadeTo(l.lightId, l.v, leftMs, s->curve, id);
  scene_ = id;
  sceneAt_ = clock_.millis() + leftMs;
}

CueTiming Playback::timing(uint8_t list) const {
  CueTiming t;
  t.list = list;
  if (list < 1 || list > kMaxLists) return t;
  const ListState &l = lists_[list - 1];
  const uint32_t now = clock_.millis();
  t.cue = static_cast<int16_t>(currentCue(list));
  if (l.pending >= 0 && cueWaiting(list)) t.pending = static_cast<int16_t>(l.pending), t.pendingLeftMs = leftOf(l.pendingAt, now);
  t.fadeLeftMs = leftOf(l.fadeAt, now);
  if (l.followArmed) t.follow = true, t.followLeftMs = leftOf(l.fadeEnd, now);
  return t;
}

void Playback::resume(const CueTiming &t) {
  ListState *st = state(t.list);
  const std::vector<Cue> *cs = cues(t.list);
  if (!st || !cs) return;
  *st = ListState();
  auto ok = [&](int i) { return i >= 0 && static_cast<size_t>(i) < cs->size(); };
  st->cue = ok(t.cue) ? t.cue : -1;
  const uint32_t now = clock_.millis();
  if (ok(t.pending)) {  // still in its delay: it starts on time, from the look that's held
    st->cue = st->pending = t.pending;
    st->pendingAt = now + t.pendingLeftMs;
    return;
  }
  if (st->cue < 0) return;
  if (t.fadeLeftMs) {
    const Cue &c = (*cs)[static_cast<size_t>(st->cue)];
    if (const Scene *s = findScene(show_, c.sceneId))
      for (const SceneLight &l : s->lights) fadeTo(l.lightId, l.v, t.fadeLeftMs, s->curve, static_cast<uint16_t>(kListOwner | t.list));
  }
  st->fadeAt = now + t.fadeLeftMs;
  if (t.follow) st->followArmed = true, st->fadeEnd = now + t.followLeftMs;
}

ShowEdit applyShowEdit(const char *json, size_t n, bool hasBase, uint32_t base, uint32_t &rev, Show &show, std::string &err,
                       const std::function<bool(size_t was, size_t now, std::string &why)> &mayGrow) {
  if (hasBase && base != rev) {
    err = "the show was changed somewhere else since this page loaded it";
    return ShowEdit::Stale;
  }
  Show next;
  if (!showFromJson(json, n, next, err)) return ShowEdit::Bad;
  const size_t was = capacity::showBytes(show), now = capacity::showBytes(next);
  if (now > was && !(mayGrow ? mayGrow(was, now, err)
                             : capacity::mayGrow("show", was, now, capacity::kShowMax, capacity::Memory(), err)))
    return ShowEdit::TooBig;
  show = std::move(next);
  if (!++rev) rev = 1;
  return ShowEdit::Applied;
}

bool Playback::grows(size_t was, size_t now) {
  refusal_.clear();
  if (now <= was) return true;
  if (mayGrow) return mayGrow(was, now, refusal_);
  return capacity::mayGrow("show", was, now, capacity::kShowMax, capacity::Memory(), refusal_);
}

uint16_t Playback::record(const std::string &nameIn, uint32_t fadeMs, uint16_t id, bool mustBeNew) {
  refusal_.clear();
  if (id > 999) return 0;  // ids are 1-999: a show holding another couldn't be loaded again
  if (mustBeNew && id && findScene(show_, id)) return 0;
  std::string name = nameIn;
  clipUtf8(name);
  Scene s;
  for (size_t i = 0; i < patch_.size() && i < merger_.fixtureCount(); i++) {
    SceneLight l;
    l.lightId = patch_[i].lightId;
    l.v = merger_.merged(i);  // the look itself, not dimmed by the grand master
    s.lights.push_back(l);
  }
  s.fadeMs = fadeMs;
  const size_t was = capacity::showBytes(show_);
  for (Scene &existing : show_.scenes)
    if (id && existing.id == id) {
      s.name = name.empty() ? existing.name : name;
      if (!grows(was, was - capacity::sceneBytes(existing) + capacity::sceneBytes(s))) return 0;
      existing.lights = s.lights;
      existing.fadeMs = fadeMs;
      if (!name.empty()) existing.name = name;
      return id;
    }
  if (show_.scenes.size() >= kMaxScenes) {
    refusal_ = "The show is full: it holds " + std::to_string(kMaxScenes) + " looks at most. Delete looks you no longer need.";
    return 0;
  }
  s.id = id ? id : nextSceneId(show_);
  if (!s.id) return 0;
  s.name = name.empty() ? "Scene " + std::to_string(s.id) : name;
  if (!grows(was, was + capacity::sceneBytes(s))) return 0;
  show_.scenes.push_back(s);
  return s.id;
}

bool Playback::deleteScene(uint16_t id) {
  auto it = std::find_if(show_.scenes.begin(), show_.scenes.end(), [&](const Scene &s) { return s.id == id; });
  if (it == show_.scenes.end()) return false;
  show_.scenes.erase(it);
  for (CueList &l : show_.lists)
    l.cues.erase(std::remove_if(l.cues.begin(), l.cues.end(), [&](const Cue &c) { return c.sceneId == id; }), l.cues.end());
  keepPlaces();  // (each list was reset to no cue)
  if (editing_ == id) editing_ = 0;  // (Update then wrote into the next look given that id)
  show_.schedule.erase(std::remove_if(show_.schedule.begin(), show_.schedule.end(),
                                      [&](const ScheduleEvent &e) { return e.act == ScheduleEvent::Do::Look && e.look == id; }),
                       show_.schedule.end());
  if (show_.powerUpScene == id) show_.powerUpScene = 0;
  return true;
}

bool Playback::setScene(uint16_t id, const std::string &nameIn, int32_t fadeMs) {
  refusal_.clear();
  for (Scene &s : show_.scenes) {
    if (s.id != id) continue;
    std::string name = nameIn;
    clipUtf8(name);
    if (!name.empty()) {
      const size_t was = capacity::showBytes(show_);
      if (!grows(was, was - capacity::jsonString(s.name) + capacity::jsonString(name))) return false;
      s.name = name;
    }
    if (fadeMs >= 0) s.fadeMs = static_cast<uint32_t>(fadeMs > 600000 ? 600000 : fadeMs);
    return true;
  }
  return false;
}

const std::vector<Cue> *Playback::cues(uint8_t list) const {
  const CueList *l = findList(show_, list);
  return l ? &l->cues : nullptr;
}

Playback::ListState *Playback::state(uint8_t list) {
  return list >= 1 && list <= kMaxLists ? &lists_[list - 1] : nullptr;
}

void Playback::setCuePosition(uint8_t list, int cue) {
  ListState *l = state(list);
  const std::vector<Cue> *c = cues(list);
  if (!l || !c) return;
  *l = ListState();
  l->cue = cue >= 0 && static_cast<size_t>(cue) < c->size() ? cue : -1;
  keepPlace(list);  // (notes its cue's look)
}

int Playback::currentCue(uint8_t list) const {
  const std::vector<Cue> *c = cues(list);
  if (!c || list < 1 || list > kMaxLists) return -1;
  const int i = lists_[list - 1].cue;
  return i >= 0 && static_cast<size_t>(i) < c->size() ? i : -1;
}

bool Playback::cueWaiting(uint8_t list) const {
  return list >= 1 && list <= kMaxLists && lists_[list - 1].pending >= 0 && cues(list);
}

void Playback::applyCue(uint8_t list, size_t index) {
  const std::vector<Cue> *cs = cues(list);
  ListState *st = state(list);
  if (!cs || !st || index >= cs->size()) return;
  const Cue &c = (*cs)[index];
  const Scene *s = findScene(show_, c.sceneId);
  const uint32_t ms = c.fadeMs >= 0 ? static_cast<uint32_t>(c.fadeMs) : (s ? s->fadeMs : 0);
  if (s)
    for (const SceneLight &l : s->lights) {
      fadeTo(l.lightId, l.v, ms, s->curve, static_cast<uint16_t>(kListOwner | list));
      if (onWake && lit(l.v)) onWake(l.lightId);
      if (onFire && fxOneShot(l.v.fxEffect())) onFire(l.lightId);
    }
  st->fadeAt = clock_.millis() + ms;
  st->fadeEnd = st->fadeAt + c.followMs;
  st->followArmed = c.follow;
}

void Playback::keepPlace(uint8_t list) {
  ListState *st = state(list);
  if (!st || st->cue < 0) return;
  const std::vector<Cue> *cs = cues(list);
  if (!cs) {  // the list is gone
    *st = ListState();
    return;
  }
  const size_t i = static_cast<size_t>(st->cue);
  if (!st->cueScene) {  // set without its look (a position from the leader): take it now
    if (i < cs->size()) st->cueScene = (*cs)[i].sceneId;
    return;
  }
  if (i < cs->size() && (*cs)[i].sceneId == st->cueScene) return;
  int best = -1;
  size_t bestD = 0;
  for (size_t k = 0; k < cs->size(); k++) {
    if ((*cs)[k].sceneId != st->cueScene) continue;
    const size_t d = k > i ? k - i : i - k;
    if (best < 0 || d < bestD) best = static_cast<int>(k), bestD = d;
  }
  if (best >= 0) {
    if (st->pending == st->cue) st->pending = best;
    st->cue = best;
    return;
  }
  // Its cue went: just before where it was, nothing pending or following
  const int at = static_cast<int>(i < cs->size() ? i : cs->size());
  *st = ListState();
  st->cue = at - 1;
  if (st->cue >= 0) st->cueScene = (*cs)[static_cast<size_t>(st->cue)].sceneId;
}

void Playback::keepPlaces() {
  for (uint8_t l = 1; l <= kMaxLists; l++) keepPlace(l);
  if (editing_ && !findScene(show_, editing_)) editing_ = 0;
}

void Playback::startCue(uint8_t list, size_t index) {
  ListState *st = state(list);
  st->cue = static_cast<int>(index);
  st->followArmed = false;
  const Cue &c = (*cues(list))[index];
  st->cueScene = c.sceneId;
  if (c.delayMs) {
    st->pending = static_cast<int>(index);
    st->pendingAt = clock_.millis() + c.delayMs;
  } else {
    st->pending = -1;
    applyCue(list, index);
  }
}

bool Playback::cueGo(uint8_t list) {
  keepPlace(list);
  const std::vector<Cue> *cs = cues(list);
  ListState *st = state(list);
  if (!cs || !st) return false;
  const int cur = st->cue >= 0 && static_cast<size_t>(st->cue) < cs->size() ? st->cue : -1;
  const size_t next = static_cast<size_t>(cur + 1);
  if (next >= cs->size()) return false;
  startCue(list, next);
  return true;
}

bool Playback::cueBack(uint8_t list) {
  keepPlace(list);
  const std::vector<Cue> *cs = cues(list);
  ListState *st = state(list);
  if (!cs || !st || st->cue <= 0 || static_cast<size_t>(st->cue) > cs->size()) return false;
  st->cue--;
  st->cueScene = (*cs)[static_cast<size_t>(st->cue)].sceneId;
  st->pending = -1;
  applyCue(list, static_cast<size_t>(st->cue));
  st->followArmed = false;  // going back never runs forward on its own
  return true;
}

bool Playback::cueGoTo(size_t index, uint8_t list) {
  const std::vector<Cue> *cs = cues(list);
  if (!cs || !state(list) || index >= cs->size()) return false;
  startCue(list, index);
  return true;
}

void Playback::release() {
  for (LightState &s : st_) s.active = s.releasing = false;
  for (LightState &s : prog_) s.active = s.releasing = false;
  for (uint16_t &o : owner_) o = 0;
  editing_ = 0;
  merger_.releaseAll(SourceKind::Playback);
  for (ListState &l : lists_) l = ListState();
  scene_ = 0;
}

bool Playback::runEvent(const ScheduleEvent &e) {
  switch (e.act) {
    case ScheduleEvent::Do::Look: return goScene(e.look, e.fadeMs);
    case ScheduleEvent::Do::Go: return cueGo(e.list);
    case ScheduleEvent::Do::Cue: return e.cue >= 1 && cueGoTo(e.cue - 1u, e.list);
    case ScheduleEvent::Do::Release:
      release();
      if (onReleaseAll) onReleaseAll();
      return true;
  }
  return false;
}

int Playback::runSchedule(int dayKey, int weekday, int minuteOfDay) {
  const int32_t key = dayKey * 1440 + minuteOfDay;
  if (key == lastScheduleKey_) return 0;
  const int32_t last = lastScheduleKey_;
  if (last >= 0 && key < last && last - key <= kRepeatMin) return 0;  // the hour again: already run
  lastScheduleKey_ = key;
  // From the minute after the last one run, when that's near enough; else this minute alone
  int32_t from = key;
  if (last >= 0 && key > last && key - last <= kCatchUpMin) from = last + 1;
  int n = 0;
  for (int32_t k = from; k <= key; k++) {
    const int32_t daysBack = dayKey - k / 1440;
    const int wd = static_cast<int>(((weekday - daysBack) % 7 + 7) % 7);
    const int m = static_cast<int>(k % 1440);
    for (const ScheduleEvent &e : show_.schedule)
      if (scheduleDue(e, wd, m) && runEvent(e)) n++;
  }
  return n;
}

bool Playback::fading() const {
  const uint32_t now = clock_.millis();
  for (const LightState &s : st_)
    if (s.active && s.dur && now - s.start < s.dur) return true;
  for (const LightState &s : prog_)
    if (s.active && s.dur && now - s.start < s.dur) return true;
  return false;
}

void Playback::tick() {
  const uint32_t now = clock_.millis();
  keepPlaces();  // (the show may have been replaced: an edit, a restore, the leader's)
  for (uint8_t id = 1; id <= kMaxLists; id++) {
    ListState &l = lists_[id - 1];
    if (l.pending >= 0 && static_cast<int32_t>(now - l.pendingAt) >= 0) {
      const size_t i = static_cast<size_t>(l.pending);
      l.pending = -1;
      applyCue(id, i);
    }
    if (l.followArmed && static_cast<int32_t>(now - l.fadeEnd) >= 0) {
      l.followArmed = false;
      cueGo(id);
    }
  }

  auto step = [&](LightState &s, const FixtureValues &to) {
    if (s.dur && now - s.start < s.dur) {
      float t = static_cast<float>(now - s.start) / static_cast<float>(s.dur);
      if (s.scurve) t = t * t * (3.0f - 2.0f * t);
      s.cur.dim = lerp8(s.from.dim, to.dim, t);
      s.cur.r = lerp8(s.from.r, to.r, t);
      s.cur.g = lerp8(s.from.g, to.g, t);
      s.cur.b = lerp8(s.from.b, to.b, t);
      s.cur.w = lerp8(s.from.w, to.w, t);
      s.cur.ct = fadeWhite(s.from.ct, to.ct, t);
      s.cur.gm = fadeWhite(s.from.gm, to.gm, t);
      s.cur.fx = to.fx;  // an effect doesn't fade: it starts (or stops) with the fade
      return false;
    }
    // The fade is over: forget it, or when millis() wraps (49.7 days) now - start is small again
    // and the fade would replay from its starting values (A-86)
    s.dur = 0;
    s.cur = to;
    return true;
  };
  for (int id = 1; id < 256; id++) {
    {
      const LightState *sp = st_.find(id), *pp = prog_.find(id);
      if (!(sp && sp->active) && !(pp && pp->active)) continue;
    }
    LightState &s = st_[id];
    LightState &p = prog_[id];
    const int i = patch_.indexOfLight(static_cast<uint8_t>(id));
    // Released, and its fade-out is done: its last value (dark) goes out this tick, and it is let
    // go on the next. Letting go at once left a bulb on the last step before dark (about 1%).
    if (s.active && step(s, s.to) && s.releasing) {
      if (!s.ending) {
        s.ending = true;
      } else {
        s.active = s.releasing = s.ending = false;
        if (!p.active) {
          if (i >= 0) merger_.releaseDirect(SourceKind::Playback, static_cast<size_t>(i));
          continue;
        }
      }
    }
    if (p.active) {
      // Releasing: back to the look under it, or out if there's none
      const bool done = step(p, p.releasing ? (s.active ? s.cur : FixtureValues()) : p.to);
      if (p.releasing && done && !s.active && !p.ending) {
        p.ending = true;  // out, with nothing under it: dark goes out first (see above)
      } else if (p.releasing && done) {
        p.active = p.releasing = p.ending = false;
        if (!s.active) {
          if (i >= 0) merger_.releaseDirect(SourceKind::Playback, static_cast<size_t>(i));
          continue;
        }
      }
    }
    if (i >= 0) merger_.setDirect(SourceKind::Playback, static_cast<size_t>(i), p.active ? p.cur : s.cur);
  }
}

}  // namespace aether
