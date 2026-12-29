// localization.h - string tables (en / ur / es / ar) for lobby + HUD,
// placeholder formatting, external table overrides, RTL helpers.
//
// All strings are UTF-8 in LOGICAL order (the order they are typed /
// read aloud). Never reverse the bytes of an RTL string to "fix" it:
// shaping (joining Arabic/Urdu letter forms) and bidi reordering are
// the text renderer's job (ui/font.h: presentation-form shaping +
// simplified bidi, SDF atlas). What this module owns is layout:
//   * IsRtl(lang)                - ur/ar lay out right-to-left
//   * LogicalAlign(lang)         - "start" alignment = Right for RTL
//   * MirrorRectX / MirrorAnchor - flip a rect/anchor in the viewport
//     so a menu column authored on the left sits on the right in RTL
//     (numbers, icons and the 3D showcase do NOT mirror).
// Only the 5x7 bitmap fallback (no TTF found) cannot shape; the SDF
// renderer draws ur/ar as connected script from these tables.
//
// Lookup falls back language -> English -> the key itself, so a
// missing translation degrades to readable text, never to blank UI.
// External tables (key = value lines, '#' comments) can override any
// built-in string per language: translators ship a text file, no
// rebuild. Placeholders are {0}, {1}, ... and must match English.
#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../ui/ui.h" // Rect / Anchor / TextAlign for the RTL helpers

namespace ne::loc {

enum class Language : uint8_t { English, Urdu, Spanish, Arabic, Count };

inline const char* LanguageCode(Language l) {
    switch (l) {
        case Language::Urdu: return "ur";
        case Language::Spanish: return "es";
        case Language::Arabic: return "ar";
        default: return "en";
    }
}
// Name in English (settings list, logs) and in its own language
// (what the player who needs it recognises).
inline const char* LanguageName(Language l) {
    switch (l) {
        case Language::Urdu: return "Urdu";
        case Language::Spanish: return "Spanish";
        case Language::Arabic: return "Arabic";
        default: return "English";
    }
}
inline const char* LanguageNativeName(Language l) {
    switch (l) {
        case Language::Urdu: return "اردو";
        case Language::Spanish: return "Español";
        case Language::Arabic: return "العربية";
        default: return "English";
    }
}
inline bool IsRtl(Language l) {
    return l == Language::Urdu || l == Language::Arabic;
}
// "ur", "ur-PK", "UR_pk", "es-419" -> language; unknown -> English.
inline Language ParseLanguage(const std::string& code) {
    std::string c;
    for (char ch : code) {
        if (ch == '-' || ch == '_') break;
        c += char(ch >= 'A' && ch <= 'Z' ? ch - 'A' + 'a' : ch);
    }
    if (c == "ur") return Language::Urdu;
    if (c == "es") return Language::Spanish;
    if (c == "ar") return Language::Arabic;
    return Language::English;
}

// Every user-facing lobby/HUD/settings/subtitle string. Add the row
// to kTable below in the same order; ValidateTables() (and the test)
// fails if a language is missing or placeholders drift from English.
enum class StringId : uint16_t {
    // Lobby / menus
    Play, Inventory, Customize, Shop, Party, Settings, Quit, Back,
    Ready, NotReady, Cancel, Matchmaking, MatchFound, Results,
    Missions, SeasonPass, Ranked, ServerBrowser, Theater, HostGame,
    Join, Solo, Duo, Squad, Training, Custom, TeamDeathmatch,
    Domination, GunGame, Infection, Players, Map, Mode, Perspective,
    FirstPerson, ThirdPerson, PlayAgain, BackToLobby, Equipped, Owned,
    Claim, Claimed, Daily, Weekly, Level, Victory, Searching, Loading,
    Connecting, Disconnected, Close, Yes, No,
    // HUD
    Health, Ammo, ReloadPrompt, Reloading, AliveCount, KillCount,
    ZoneShrinking, GetToZone, Downed, RevivePrompt, PickupPrompt,
    Interact, Spectating, LowHealth, Eliminated, YouDied, Placement,
    // Settings / accessibility
    Language, Accessibility, Colorblind, ColorblindOff,
    ColorblindProtan, ColorblindDeutan, ColorblindTritan,
    ColorblindAchroma, Subtitles, SoundCaptions, SubtitleSize,
    RemapKeys, PressKey, ResetDefaults, Unbind, KeyConflict,
    AimAssist, AimAssistStrength, On, Off, Apply,
    // Remappable actions (names mirror platform/input.h actions)
    ActMoveForward, ActMoveBack, ActMoveLeft, ActMoveRight, ActJump,
    ActSprint, ActCrouch, ActFire, ActAim, ActReload, ActWeapon1,
    ActWeapon2, ActWeapon3, ActThrowable, ActHeal, ActDrink,
    ActFireMode, ActInteract, ActVehicle, ActMenu, ActPing, ActVoice,
    // Subtitle sound cues (order mirrors app/map_app.h SoundEventType)
    CueGunshot, CueReload, CueDryFire, CueWeaponSwitch, CueHitmarker,
    CueHurt, CueFootstep, CueBotFootstep, CueZoneWarning, CuePickup,
    CueDeath, CueVehicleEnter, CueVehicleExit, CueVehicleCrash,
    CuePlaneJump, CueChuteDeploy, CueLanding, CueThunder, CuePing,
    CueDowned, CueRevive, CueAirdrop, CueExplosion, CueFlashPop,
    CueSmokePop, CueFireIgnite, CueThrowItem, CueBounce, CueHealUse,
    CueDrinkUse,
    // Subtitle direction / distance
    DirFront, DirFrontRight, DirRight, DirBackRight, DirBack,
    DirBackLeft, DirLeft, DirFrontLeft, DistNear, DistMid, DistFar,
    Count
};

struct StringRow {
    StringId id;
    const char* key;
    const char* en;
    const char* ur;
    const char* es;
    const char* ar;
};

// clang-format off
inline const StringRow kTable[] = {
    {StringId::Play, "lobby.play", "PLAY", "کھیلیں", "JUGAR", "العب"},
    {StringId::Inventory, "lobby.inventory", "INVENTORY", "سامان", "INVENTARIO", "المخزون"},
    {StringId::Customize, "lobby.customize", "CUSTOMIZE", "حسبِ پسند", "PERSONALIZAR", "تخصيص"},
    {StringId::Shop, "lobby.shop", "SHOP", "دکان", "TIENDA", "المتجر"},
    {StringId::Party, "lobby.party", "PARTY", "ٹیم", "GRUPO", "الفريق"},
    {StringId::Settings, "lobby.settings", "SETTINGS", "ترتیبات", "AJUSTES", "الإعدادات"},
    {StringId::Quit, "lobby.quit", "QUIT", "باہر نکلیں", "SALIR", "خروج"},
    {StringId::Back, "common.back", "BACK", "واپس", "ATRÁS", "رجوع"},
    {StringId::Ready, "lobby.ready", "READY", "تیار", "LISTO", "جاهز"},
    {StringId::NotReady, "lobby.not_ready", "NOT READY", "تیار نہیں", "NO LISTO", "غير جاهز"},
    {StringId::Cancel, "common.cancel", "CANCEL", "منسوخ کریں", "CANCELAR", "إلغاء"},
    {StringId::Matchmaking, "lobby.matchmaking", "MATCHMAKING", "میچ تلاش ہو رہا ہے", "BUSCANDO PARTIDA", "البحث عن مباراة"},
    {StringId::MatchFound, "lobby.match_found", "MATCH FOUND", "میچ مل گیا", "PARTIDA ENCONTRADA", "تم العثور على مباراة"},
    {StringId::Results, "lobby.results", "MATCH RESULTS", "میچ کے نتائج", "RESULTADOS", "نتائج المباراة"},
    {StringId::Missions, "lobby.missions", "MISSIONS", "مشنز", "MISIONES", "المهام"},
    {StringId::SeasonPass, "lobby.season_pass", "SEASON PASS", "سیزن پاس", "PASE DE TEMPORADA", "بطاقة الموسم"},
    {StringId::Ranked, "lobby.ranked", "RANKED", "درجہ بندی", "CLASIFICATORIA", "المصنّفة"},
    {StringId::ServerBrowser, "lobby.servers", "LAN SERVERS", "سرورز", "SERVIDORES LAN", "خوادم الشبكة"},
    {StringId::Theater, "lobby.theater", "REPLAY THEATER", "ری پلے تھیٹر", "REPETICIONES", "مسرح الإعادة"},
    {StringId::HostGame, "lobby.host", "HOST GAME", "گیم میزبانی کریں", "CREAR PARTIDA", "استضافة مباراة"},
    {StringId::Join, "lobby.join", "JOIN", "شامل ہوں", "UNIRSE", "انضمام"},
    {StringId::Solo, "mode.solo", "Solo", "اکیلا", "Individual", "فردي"},
    {StringId::Duo, "mode.duo", "Duo", "جوڑی", "Dúo", "ثنائي"},
    {StringId::Squad, "mode.squad", "Squad", "دستہ", "Escuadrón", "فرقة"},
    {StringId::Training, "mode.training", "Training", "تربیت", "Entrenamiento", "تدريب"},
    {StringId::Custom, "mode.custom", "Custom", "حسبِ پسند", "Personalizada", "مخصصة"},
    {StringId::TeamDeathmatch, "mode.tdm", "Team Deathmatch", "ٹیم ڈیتھ میچ", "Duelo por equipos", "مباراة فرق"},
    {StringId::Domination, "mode.domination", "Domination", "قبضہ", "Dominio", "السيطرة"},
    {StringId::GunGame, "mode.gun_game", "Gun Game", "گن گیم", "Juego de armas", "لعبة الأسلحة"},
    {StringId::Infection, "mode.infection", "Infection", "انفیکشن", "Infección", "العدوى"},
    {StringId::Players, "lobby.players", "PLAYERS", "کھلاڑی", "JUGADORES", "اللاعبون"},
    {StringId::Map, "lobby.map", "MAP", "نقشہ", "MAPA", "الخريطة"},
    {StringId::Mode, "lobby.mode", "MODE", "موڈ", "MODO", "الوضع"},
    {StringId::Perspective, "lobby.perspective", "PERSPECTIVE", "نظارہ", "PERSPECTIVA", "المنظور"},
    {StringId::FirstPerson, "lobby.fpp", "First Person", "پہلا شخص", "Primera persona", "منظور الشخص الأول"},
    {StringId::ThirdPerson, "lobby.tpp", "Third Person", "تیسرا شخص", "Tercera persona", "منظور الشخص الثالث"},
    {StringId::PlayAgain, "lobby.play_again", "PLAY AGAIN", "دوبارہ کھیلیں", "JUGAR OTRA VEZ", "العب مجددًا"},
    {StringId::BackToLobby, "lobby.back_to_lobby", "BACK TO LOBBY", "لابی میں واپس", "VOLVER AL LOBBY", "العودة إلى الردهة"},
    {StringId::Equipped, "lobby.equipped", "EQUIPPED", "لگا ہوا", "EQUIPADO", "مجهّز"},
    {StringId::Owned, "lobby.owned", "OWNED", "ملکیت", "EN PROPIEDAD", "مملوك"},
    {StringId::Claim, "lobby.claim", "Claim", "حاصل کریں", "Reclamar", "استلام"},
    {StringId::Claimed, "lobby.claimed", "Claimed", "حاصل ہو گیا", "Reclamado", "تم الاستلام"},
    {StringId::Daily, "lobby.daily", "DAILY", "روزانہ", "DIARIAS", "يومي"},
    {StringId::Weekly, "lobby.weekly", "WEEKLY", "ہفتہ وار", "SEMANALES", "أسبوعي"},
    {StringId::Level, "lobby.level", "LEVEL {0}", "درجہ {0}", "NIVEL {0}", "المستوى {0}"},
    {StringId::Victory, "lobby.victory", "WINNER WINNER!", "فتح مبارک!", "¡VICTORIA!", "الفوز!"},
    {StringId::Searching, "common.searching", "Searching...", "تلاش جاری ہے...", "Buscando...", "جارٍ البحث..."},
    {StringId::Loading, "common.loading", "Loading...", "لوڈ ہو رہا ہے...", "Cargando...", "جارٍ التحميل..."},
    {StringId::Connecting, "common.connecting", "Connecting...", "رابطہ ہو رہا ہے...", "Conectando...", "جارٍ الاتصال..."},
    {StringId::Disconnected, "common.disconnected", "Disconnected", "رابطہ ٹوٹ گیا", "Desconectado", "انقطع الاتصال"},
    {StringId::Close, "common.close", "Close", "بند کریں", "Cerrar", "إغلاق"},
    {StringId::Yes, "common.yes", "Yes", "ہاں", "Sí", "نعم"},
    {StringId::No, "common.no", "No", "نہیں", "No", "لا"},
    // HUD
    {StringId::Health, "hud.health", "HEALTH", "صحت", "SALUD", "الصحة"},
    {StringId::Ammo, "hud.ammo", "{0} / {1}", "{0} / {1}", "{0} / {1}", "{0} / {1}"},
    {StringId::ReloadPrompt, "hud.reload_prompt", "Press {0} to reload", "دوبارہ بھرنے کے لیے {0} دبائیں", "Pulsa {0} para recargar", "اضغط {0} لإعادة التلقيم"},
    {StringId::Reloading, "hud.reloading", "Reloading...", "دوبارہ بھر رہا ہے...", "Recargando...", "جارٍ إعادة التلقيم..."},
    {StringId::AliveCount, "hud.alive", "{0} ALIVE", "{0} زندہ", "{0} VIVOS", "{0} على قيد الحياة"},
    {StringId::KillCount, "hud.kills", "{0} KILLS", "{0} قتل", "{0} ELIMINACIONES", "{0} قتلات"},
    {StringId::ZoneShrinking, "hud.zone_shrinking", "ZONE SHRINKING", "زون سکڑ رہا ہے", "LA ZONA SE REDUCE", "المنطقة تتقلص"},
    {StringId::GetToZone, "hud.get_to_zone", "GET TO THE ZONE", "زون میں جائیں", "VE A LA ZONA", "اذهب إلى المنطقة"},
    {StringId::Downed, "hud.downed", "DOWNED", "گر گیا", "DERRIBADO", "ساقط"},
    {StringId::RevivePrompt, "hud.revive_prompt", "Hold {0} to revive", "اٹھانے کے لیے {0} دبائے رکھیں", "Mantén {0} para reanimar", "اضغط مطولًا {0} للإنعاش"},
    {StringId::PickupPrompt, "hud.pickup_prompt", "Pick up {0}", "{0} اٹھائیں", "Recoger {0}", "التقط {0}"},
    {StringId::Interact, "hud.interact", "Interact", "عمل کریں", "Interactuar", "تفاعل"},
    {StringId::Spectating, "hud.spectating", "Spectating {0}", "{0} کو دیکھ رہے ہیں", "Observando a {0}", "مشاهدة {0}"},
    {StringId::LowHealth, "hud.low_health", "LOW HEALTH", "صحت کم ہے", "SALUD BAJA", "صحة منخفضة"},
    {StringId::Eliminated, "hud.eliminated", "Eliminated {0}", "{0} ختم", "Eliminaste a {0}", "قضيت على {0}"},
    {StringId::YouDied, "hud.you_died", "YOU DIED", "آپ مر گئے", "HAS MUERTO", "لقد مت"},
    {StringId::Placement, "hud.placement", "#{0} / {1}", "#{0} / {1}", "#{0} / {1}", "#{0} / {1}"},
    // Settings / accessibility
    {StringId::Language, "settings.language", "Language", "زبان", "Idioma", "اللغة"},
    {StringId::Accessibility, "settings.accessibility", "ACCESSIBILITY", "رسائی", "ACCESIBILIDAD", "إمكانية الوصول"},
    {StringId::Colorblind, "a11y.colorblind", "Colorblind Mode", "رنگ اندھا پن موڈ", "Modo daltónico", "وضع عمى الألوان"},
    {StringId::ColorblindOff, "a11y.colorblind.off", "Off", "بند", "Desactivado", "إيقاف"},
    {StringId::ColorblindProtan, "a11y.colorblind.protan", "Protanopia (red-blind)", "پروٹانوپیا (سرخ)", "Protanopía (rojo)", "عمى الأحمر"},
    {StringId::ColorblindDeutan, "a11y.colorblind.deutan", "Deuteranopia (green-blind)", "ڈیوٹرانوپیا (سبز)", "Deuteranopía (verde)", "عمى الأخضر"},
    {StringId::ColorblindTritan, "a11y.colorblind.tritan", "Tritanopia (blue-blind)", "ٹرائٹانوپیا (نیلا)", "Tritanopía (azul)", "عمى الأزرق"},
    {StringId::ColorblindAchroma, "a11y.colorblind.achroma", "Achromatopsia (no color)", "رنگ کے بغیر", "Acromatopsia (sin color)", "عمى الألوان الكامل"},
    {StringId::Subtitles, "a11y.subtitles", "Subtitles", "ذیلی عنوانات", "Subtítulos", "الترجمة"},
    {StringId::SoundCaptions, "a11y.sound_captions", "Sound Event Captions", "آواز کے عنوانات", "Descripciones de sonidos", "وصف الأصوات"},
    {StringId::SubtitleSize, "a11y.subtitle_size", "Subtitle Size", "عنوان کا سائز", "Tamaño de subtítulos", "حجم الترجمة"},
    {StringId::RemapKeys, "a11y.remap", "REMAP KEYS", "بٹن بدلیں", "REASIGNAR TECLAS", "إعادة تعيين الأزرار"},
    {StringId::PressKey, "a11y.press_key", "Press a key...", "کوئی بٹن دبائیں...", "Pulsa una tecla...", "اضغط زرًا..."},
    {StringId::ResetDefaults, "a11y.reset_defaults", "Reset Defaults", "اصل ترتیبات", "Restablecer", "إعادة الافتراضي"},
    {StringId::Unbind, "a11y.unbind", "Unbind", "ہٹائیں", "Quitar", "إلغاء التعيين"},
    {StringId::KeyConflict, "a11y.key_conflict", "Already used by {0}", "پہلے سے {0} کے لیے ہے", "Ya usado por {0}", "مستخدم من قبل {0}"},
    {StringId::AimAssist, "a11y.aim_assist", "Aim Assist (controller)", "نشانہ مدد (کنٹرولر)", "Ayuda de mira (mando)", "مساعدة التصويب (يد التحكم)"},
    {StringId::AimAssistStrength, "a11y.aim_assist_strength", "Aim Assist Strength", "نشانہ مدد کی طاقت", "Intensidad de la ayuda", "قوة مساعدة التصويب"},
    {StringId::On, "common.on", "ON", "چالو", "SÍ", "تشغيل"},
    {StringId::Off, "common.off", "OFF", "بند", "NO", "إيقاف"},
    {StringId::Apply, "common.apply", "Apply", "لاگو کریں", "Aplicar", "تطبيق"},
    // Actions
    {StringId::ActMoveForward, "action.move_forward", "Move Forward", "آگے بڑھیں", "Avanzar", "التقدم"},
    {StringId::ActMoveBack, "action.move_back", "Move Back", "پیچھے ہٹیں", "Retroceder", "التراجع"},
    {StringId::ActMoveLeft, "action.move_left", "Move Left", "بائیں جائیں", "Izquierda", "اليسار"},
    {StringId::ActMoveRight, "action.move_right", "Move Right", "دائیں جائیں", "Derecha", "اليمين"},
    {StringId::ActJump, "action.jump", "Jump", "چھلانگ", "Saltar", "القفز"},
    {StringId::ActSprint, "action.sprint", "Sprint", "تیز دوڑ", "Correr", "الركض"},
    {StringId::ActCrouch, "action.crouch", "Crouch", "جھکیں", "Agacharse", "الانحناء"},
    {StringId::ActFire, "action.fire", "Fire", "فائر", "Disparar", "إطلاق النار"},
    {StringId::ActAim, "action.aim", "Aim", "نشانہ", "Apuntar", "التصويب"},
    {StringId::ActReload, "action.reload", "Reload", "دوبارہ بھریں", "Recargar", "إعادة التلقيم"},
    {StringId::ActWeapon1, "action.weapon_1", "Weapon 1", "ہتھیار 1", "Arma 1", "السلاح 1"},
    {StringId::ActWeapon2, "action.weapon_2", "Weapon 2", "ہتھیار 2", "Arma 2", "السلاح 2"},
    {StringId::ActWeapon3, "action.weapon_3", "Weapon 3", "ہتھیار 3", "Arma 3", "السلاح 3"},
    {StringId::ActThrowable, "action.throwable", "Throwable", "پھینکنے والی چیز", "Arrojadizo", "القذائف"},
    {StringId::ActHeal, "action.heal", "Heal", "علاج", "Curarse", "العلاج"},
    {StringId::ActDrink, "action.drink", "Energy Drink", "انرجی ڈرنک", "Bebida energética", "مشروب الطاقة"},
    {StringId::ActFireMode, "action.fire_mode", "Fire Mode", "فائر موڈ", "Modo de disparo", "وضع الإطلاق"},
    {StringId::ActInteract, "action.interact", "Interact / Loot", "عمل / سامان", "Interactuar / Botín", "تفاعل / غنائم"},
    {StringId::ActVehicle, "action.vehicle", "Vehicle / Parachute", "گاڑی / پیراشوٹ", "Vehículo / Paracaídas", "المركبة / المظلة"},
    {StringId::ActMenu, "action.menu", "Menu", "مینو", "Menú", "القائمة"},
    {StringId::ActPing, "action.ping", "Ping", "پنگ", "Marcador", "إشارة"},
    {StringId::ActVoice, "action.voice_ptt", "Voice (push to talk)", "آواز (دبا کر بولیں)", "Voz (pulsar para hablar)", "الصوت (اضغط للتحدث)"},
    // Subtitle cues
    {StringId::CueGunshot, "cue.gunshot", "gunshot", "گولی کی آواز", "disparo", "صوت إطلاق نار"},
    {StringId::CueReload, "cue.reload", "reloading", "دوبارہ بھر رہا ہے", "recargando", "إعادة تلقيم"},
    {StringId::CueDryFire, "cue.dry_fire", "empty click", "خالی کلک", "clic vacío", "نقرة فارغة"},
    {StringId::CueWeaponSwitch, "cue.weapon_switch", "weapon switch", "ہتھیار بدلا", "cambio de arma", "تبديل السلاح"},
    {StringId::CueHitmarker, "cue.hitmarker", "hit", "لگا", "impacto", "إصابة"},
    {StringId::CueHurt, "cue.hurt", "taking damage", "نقصان ہو رہا ہے", "recibiendo daño", "تتلقى ضررًا"},
    {StringId::CueFootstep, "cue.footstep", "footsteps", "قدموں کی آواز", "pasos", "خطوات"},
    {StringId::CueBotFootstep, "cue.bot_footstep", "footsteps", "قدموں کی آواز", "pasos", "خطوات"},
    {StringId::CueZoneWarning, "cue.zone_warning", "zone warning", "زون کی تنبیہ", "aviso de zona", "تحذير المنطقة"},
    {StringId::CuePickup, "cue.pickup", "picked up item", "چیز اٹھائی", "objeto recogido", "التقطت عنصرًا"},
    {StringId::CueDeath, "cue.death", "player down", "کھلاڑی گر گیا", "jugador caído", "سقط لاعب"},
    {StringId::CueVehicleEnter, "cue.vehicle_enter", "entering vehicle", "گاڑی میں سوار", "subiendo al vehículo", "ركوب المركبة"},
    {StringId::CueVehicleExit, "cue.vehicle_exit", "leaving vehicle", "گاڑی سے اترا", "bajando del vehículo", "النزول من المركبة"},
    {StringId::CueVehicleCrash, "cue.vehicle_crash", "vehicle crash", "گاڑی ٹکرائی", "choque de vehículo", "اصطدام مركبة"},
    {StringId::CuePlaneJump, "cue.plane_jump", "jumping from plane", "جہاز سے چھلانگ", "salto del avión", "القفز من الطائرة"},
    {StringId::CueChuteDeploy, "cue.chute_deploy", "parachute opens", "پیراشوٹ کھلا", "paracaídas abierto", "فتح المظلة"},
    {StringId::CueLanding, "cue.landing", "landing", "اترنا", "aterrizaje", "الهبوط"},
    {StringId::CueThunder, "cue.thunder", "thunder", "گرج", "trueno", "رعد"},
    {StringId::CuePing, "cue.ping", "ping", "پنگ", "marcador", "إشارة"},
    {StringId::CueDowned, "cue.downed", "teammate downed", "ساتھی گر گیا", "compañero derribado", "سقط زميل"},
    {StringId::CueRevive, "cue.revive", "teammate revived", "ساتھی اٹھ گیا", "compañero reanimado", "تم إنعاش زميل"},
    {StringId::CueAirdrop, "cue.airdrop", "airdrop", "ایئر ڈراپ", "suministros aéreos", "إسقاط جوي"},
    {StringId::CueExplosion, "cue.explosion", "explosion", "دھماکا", "explosión", "انفجار"},
    {StringId::CueFlashPop, "cue.flash_pop", "flashbang", "فلیش بینگ", "granada cegadora", "قنبلة وميض"},
    {StringId::CueSmokePop, "cue.smoke_pop", "smoke grenade", "دھوئیں کا گولہ", "granada de humo", "قنبلة دخان"},
    {StringId::CueFireIgnite, "cue.fire_ignite", "fire ignites", "آگ لگی", "fuego", "اشتعال النار"},
    {StringId::CueThrowItem, "cue.throw_item", "throwing", "پھینک رہا ہے", "lanzando", "رمي"},
    {StringId::CueBounce, "cue.bounce", "object bouncing", "چیز اچھلی", "objeto rebotando", "ارتداد جسم"},
    {StringId::CueHealUse, "cue.heal_use", "healing", "علاج ہو رہا ہے", "curándose", "العلاج"},
    {StringId::CueDrinkUse, "cue.drink_use", "drinking", "پی رہا ہے", "bebiendo", "الشرب"},
    {StringId::DirFront, "dir.front", "ahead", "سامنے", "delante", "أمامك"},
    {StringId::DirFrontRight, "dir.front_right", "front-right", "سامنے دائیں", "delante a la derecha", "أمامك يمينًا"},
    {StringId::DirRight, "dir.right", "right", "دائیں", "derecha", "يمينك"},
    {StringId::DirBackRight, "dir.back_right", "back-right", "پیچھے دائیں", "detrás a la derecha", "خلفك يمينًا"},
    {StringId::DirBack, "dir.back", "behind", "پیچھے", "detrás", "خلفك"},
    {StringId::DirBackLeft, "dir.back_left", "back-left", "پیچھے بائیں", "detrás a la izquierda", "خلفك يسارًا"},
    {StringId::DirLeft, "dir.left", "left", "بائیں", "izquierda", "يسارك"},
    {StringId::DirFrontLeft, "dir.front_left", "front-left", "سامنے بائیں", "delante a la izquierda", "أمامك يسارًا"},
    {StringId::DistNear, "dist.near", "near", "قریب", "cerca", "قريب"},
    {StringId::DistMid, "dist.mid", "mid-distance", "درمیانی فاصلہ", "distancia media", "مسافة متوسطة"},
    {StringId::DistFar, "dist.far", "far", "دور", "lejos", "بعيد"},
};
// clang-format on

inline const StringRow* Row(StringId id) {
    const size_t i = size_t(id);
    if (i >= sizeof(kTable) / sizeof(kTable[0])) return nullptr;
    return kTable[i].id == id ? &kTable[i] : nullptr;
}
inline const char* BuiltIn(StringId id, Language l) {
    const StringRow* r = Row(id);
    if (!r) return "";
    switch (l) {
        case Language::Urdu: return r->ur;
        case Language::Spanish: return r->es;
        case Language::Arabic: return r->ar;
        default: return r->en;
    }
}
inline StringId IdForKey(const std::string& key, bool* found = nullptr) {
    for (const auto& r : kTable)
        if (key == r.key) {
            if (found) *found = true;
            return r.id;
        }
    if (found) *found = false;
    return StringId::Play;
}

// Highest {n} placeholder index in a template, -1 when none.
inline int MaxPlaceholder(const std::string& s) {
    int best = -1;
    for (size_t i = 0; i + 2 < s.size(); ++i) {
        if (s[i] != '{' || s[i + 1] < '0' || s[i + 1] > '9') continue;
        size_t j = i + 1;
        int n = 0;
        while (j < s.size() && s[j] >= '0' && s[j] <= '9')
            n = n * 10 + (s[j++] - '0');
        if (j < s.size() && s[j] == '}') best = std::max(best, n);
    }
    return best;
}

// Table sanity: one row per id in order, no empty cell, placeholder
// arity identical across languages. Returns "" when valid.
inline std::string ValidateTables() {
    const size_t rows = sizeof(kTable) / sizeof(kTable[0]);
    if (rows != size_t(StringId::Count))
        return "row count != StringId::Count";
    std::unordered_map<std::string, int> keys;
    for (size_t i = 0; i < rows; ++i) {
        const StringRow& r = kTable[i];
        if (size_t(r.id) != i) return std::string("row out of order: ") + r.key;
        if (!keys.emplace(r.key, 1).second)
            return std::string("duplicate key: ") + r.key;
        const char* cells[4] = {r.en, r.ur, r.es, r.ar};
        for (const char* c : cells)
            if (!c || !*c) return std::string("empty cell: ") + r.key;
        const int want = MaxPlaceholder(r.en);
        for (int k = 1; k < 4; ++k)
            if (MaxPlaceholder(cells[k]) != want)
                return std::string("placeholder mismatch: ") + r.key;
    }
    return "";
}

// Replace {0}..{n} with args; a missing arg leaves its placeholder
// visible (a bug you can see beats a silently wrong number).
inline std::string FormatTemplate(const std::string& tmpl,
                                  const std::vector<std::string>& args) {
    std::string out;
    for (size_t i = 0; i < tmpl.size();) {
        if (tmpl[i] == '{' && i + 2 < tmpl.size() &&
            tmpl[i + 1] >= '0' && tmpl[i + 1] <= '9') {
            size_t j = i + 1;
            int n = 0;
            while (j < tmpl.size() && tmpl[j] >= '0' && tmpl[j] <= '9')
                n = n * 10 + (tmpl[j++] - '0');
            if (j < tmpl.size() && tmpl[j] == '}' &&
                n < int(args.size())) {
                out += args[size_t(n)];
                i = j + 1;
                continue;
            }
        }
        out += tmpl[i++];
    }
    return out;
}

// --- UTF-8 helpers (validation / RTL detection for mixed text) -----
inline bool Utf8Valid(const std::string& s) {
    for (size_t i = 0; i < s.size();) {
        const auto c = uint8_t(s[i]);
        size_t len = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2
                     : (c & 0xF0) == 0xE0 ? 3
                     : (c & 0xF8) == 0xF0 ? 4 : 0;
        if (len == 0 || i + len > s.size()) return false;
        if (len == 2 && c < 0xC2) return false; // overlong
        for (size_t k = 1; k < len; ++k)
            if ((uint8_t(s[i + k]) & 0xC0) != 0x80) return false;
        i += len;
    }
    return true;
}
inline size_t CodepointCount(const std::string& s) {
    size_t n = 0;
    for (char ch : s)
        if ((uint8_t(ch) & 0xC0) != 0x80) ++n;
    return n;
}
// True when the text contains Arabic-script codepoints (Urdu/Arabic).
inline bool ContainsRtlScript(const std::string& s) {
    for (size_t i = 0; i < s.size();) {
        const auto c = uint8_t(s[i]);
        uint32_t cp = 0;
        size_t len = 1;
        if (c < 0x80) cp = c;
        else if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) {
            cp = ((c & 0x1F) << 6) | (uint8_t(s[i + 1]) & 0x3F); len = 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) {
            cp = ((c & 0x0F) << 12) | ((uint8_t(s[i + 1]) & 0x3F) << 6) |
                 (uint8_t(s[i + 2]) & 0x3F); len = 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < s.size()) {
            len = 4;
        } else return false;
        if ((cp >= 0x0590 && cp <= 0x08FF) || // Hebrew + Arabic blocks
            (cp >= 0xFB1D && cp <= 0xFDFF) ||
            (cp >= 0xFE70 && cp <= 0xFEFF))
            return true;
        i += len;
    }
    return false;
}

// --- RTL layout helpers ---------------------------------------------
// Logical "start" alignment for body text in this language.
inline engine::ui::TextAlign StartAlign(Language l) {
    return IsRtl(l) ? engine::ui::TextAlign::Right
                    : engine::ui::TextAlign::Left;
}
inline engine::ui::TextAlign EndAlign(Language l) {
    return IsRtl(l) ? engine::ui::TextAlign::Left
                    : engine::ui::TextAlign::Right;
}
// Mirror a rect horizontally inside a viewport of the given width.
// Use for menu columns / HUD clusters authored for LTR; do not mirror
// the minimap, compass, or anything tied to world direction.
inline engine::ui::Rect MirrorRectX(engine::ui::Rect r, float viewportW) {
    return {viewportW - r.x - r.w, r.y, r.w, r.h};
}
inline engine::ui::Anchor MirrorAnchor(engine::ui::Anchor a) {
    using engine::ui::Anchor;
    switch (a) {
        case Anchor::TopLeft: return Anchor::TopRight;
        case Anchor::TopRight: return Anchor::TopLeft;
        case Anchor::CenterLeft: return Anchor::CenterRight;
        case Anchor::CenterRight: return Anchor::CenterLeft;
        case Anchor::BottomLeft: return Anchor::BottomRight;
        case Anchor::BottomRight: return Anchor::BottomLeft;
        default: return a; // centred / fill anchors are symmetric
    }
}

// --- Localizer --------------------------------------------------------
class Localizer {
public:
    Language language = Language::English;

    void SetLanguage(Language l) { language = l; }
    bool Rtl() const { return IsRtl(language); }

    std::string Get(StringId id) const {
        if (const std::string* o = Override(id, language)) return *o;
        const char* s = BuiltIn(id, language);
        if (s && *s) return s;
        const StringRow* r = Row(id);
        return r ? r->en : "";
    }
    // Key lookup for data-driven UI; unknown keys echo back (visible
    // in QA) instead of rendering blank.
    std::string Get(const std::string& key) const {
        bool found = false;
        const StringId id = IdForKey(key, &found);
        return found ? Get(id) : key;
    }
    std::string Format(StringId id,
                       const std::vector<std::string>& args) const {
        return FormatTemplate(Get(id), args);
    }
    std::string Format(StringId id, const std::string& a) const {
        return Format(id, std::vector<std::string>{a});
    }
    std::string Format(StringId id, const std::string& a,
                       const std::string& b) const {
        return Format(id, std::vector<std::string>{a, b});
    }

    // External table: "key = value" lines, '#' comments, blank lines
    // ignored. Unknown keys are reported, not fatal. Returns the
    // number of strings applied; errors (if given) gets one line per
    // problem. Overrides are per language and beat the built-ins.
    int LoadTable(Language lang, const std::string& text,
                  std::string* errors = nullptr) {
        int applied = 0;
        size_t pos = 0;
        while (pos <= text.size()) {
            const size_t eol = text.find('\n', pos);
            std::string line = text.substr(
                pos, eol == std::string::npos ? std::string::npos
                                              : eol - pos);
            pos = eol == std::string::npos ? text.size() + 1 : eol + 1;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const std::string t = Trim(line);
            if (t.empty() || t[0] == '#') continue;
            const size_t eq = t.find('=');
            if (eq == std::string::npos) {
                if (errors) *errors += "no '=' in: " + t + "\n";
                continue;
            }
            const std::string key = Trim(t.substr(0, eq));
            const std::string value = Trim(t.substr(eq + 1));
            bool found = false;
            const StringId id = IdForKey(key, &found);
            if (!found) {
                if (errors) *errors += "unknown key: " + key + "\n";
                continue;
            }
            if (value.empty() || !Utf8Valid(value)) {
                if (errors) *errors += "bad value for: " + key + "\n";
                continue;
            }
            overrides_[size_t(lang)][size_t(id)] = value;
            ++applied;
        }
        return applied;
    }
    void ClearOverrides() {
        for (auto& m : overrides_) m.clear();
    }
    // Dump a language as an editable table (translator starting point).
    std::string ExportTable(Language lang) const {
        std::string out = "# NewEngine strings: ";
        out += LanguageCode(lang);
        out += "\n";
        for (const auto& r : kTable) {
            out += r.key;
            out += " = ";
            const std::string* o = Override(r.id, lang);
            out += o ? *o : BuiltIn(r.id, lang);
            out += "\n";
        }
        return out;
    }

private:
    std::unordered_map<size_t, std::string>
        overrides_[size_t(Language::Count)];
    const std::string* Override(StringId id, Language lang) const {
        const auto& m = overrides_[size_t(lang)];
        auto it = m.find(size_t(id));
        return it == m.end() ? nullptr : &it->second;
    }
    static std::string Trim(const std::string& s) {
        size_t b = 0, e = s.size();
        while (b < e && (s[b] == ' ' || s[b] == '\t')) ++b;
        while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t')) --e;
        return s.substr(b, e - b);
    }
};

} // namespace ne::loc
