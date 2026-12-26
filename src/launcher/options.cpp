#include "tdur/launcher/options.hpp"

#include "tdur/launcher/json.hpp"
#include "tdur/launcher/system_preferences.hpp"

#include <algorithm>
#include <iterator>
#include <utility>

namespace tdur::launcher {
namespace {

// Reasons shared by many options.
constexpr Text kComingRetail{"Pas encore disponible avec le jeu PC 1.66 A.",
                             "Not available yet with the PC 1.66 A game."};
constexpr Text kComingNative{"Arrive avec le client natif, en préparation.",
                             "Comes with the native client, in preparation."};
constexpr Text kComingPort{"Prévu, pas encore disponible.",
                           "Planned, not available yet."};
constexpr Text kOriginalRenderer{
    "Impossible sur le rendu Direct3D 9 d'origine ; prévu avec le client "
    "natif.",
    "Impossible on the original Direct3D 9 renderer; planned with the native "
    "client."};
constexpr Text kNotInMod{"Absente de cette version du mod.",
                         "Not in this version of the mod."};
constexpr Text kNoReason{"", ""};

constexpr Text kNeedsPlay{"S'appliquera quand Jouer sera disponible.",
                          "Applies once Play is available."};

constexpr TargetRule kAvailable{Availability::available, kNoReason, ""};
// Works through the player mode: active only once Play is (capability
// "play", reported with the installed player).
constexpr TargetRule kWithPlay{Availability::needs_capability, kNeedsPlay,
                               "play"};
constexpr Text kComingLauncher{"Arrive avec une prochaine version du lanceur.",
                               "Comes with a coming version of the launcher."};
constexpr TargetRule kLauncherComing{Availability::coming, kComingLauncher, ""};
// The Discord status needs the Discord application of the build, which the
// launcher's window declares as the capability launcher-discord.
constexpr TargetRule kWithDiscord{Availability::needs_capability,
                                  kComingLauncher, "launcher-discord"};
constexpr TargetRule kRetailComing{Availability::coming, kComingRetail, ""};
constexpr TargetRule kNativeComing{Availability::coming, kComingNative, ""};
constexpr TargetRule kPortComing{Availability::coming, kComingPort, ""};
constexpr TargetRule kRetailImpossible{Availability::impossible,
                                       kOriginalRenderer, ""};
// Active once the player mode declares that the whole chain applies them
// (player mode and mod): never shown active before it acts.
constexpr Text kNextPlayer{"Arrive avec la prochaine version du mode joueur.",
                           "Comes with the next version of the player mode."};
constexpr TargetRule kWithResolution{Availability::needs_capability,
                                     kNextPlayer, "display-resolution"};
constexpr TargetRule kWithGraphics{Availability::needs_capability, kNextPlayer,
                                   "graphics-settings"};
// The level of detail and brightness apply when the installed
// player mode advertises graphics-detail (TDUR_APPLY_GRAPHICS q<n>, b<n>).
constexpr TargetRule kWithDetail{Availability::needs_capability, kNextPlayer,
                                 "graphics-detail"};
constexpr TargetRule kWithTextureFilter{Availability::needs_capability,
                                        kNextPlayer, "texture-filter"};
constexpr TargetRule kWithViewDistance{Availability::needs_capability,
                                       kNextPlayer, "view-distance"};
constexpr TargetRule kWithFrameCap{Availability::needs_capability, kNextPlayer,
                                   "frame-cap-choice"};
constexpr TargetRule kWithPanel{Availability::needs_capability, kNextPlayer,
                                "performance-panel"};
constexpr TargetRule kWithLanguage{Availability::needs_capability, kNextPlayer,
                                   "game-language"};
// The preset "game settings" writes nothing: the game keeps its own
// anti-aliasing and lighting too.
constexpr Text kGamePreset{
    "Le préréglage « Réglages du jeu » garde ceux du jeu.",
    "The \"Game settings\" preset keeps the game's own."};
constexpr std::string_view kUnderPreset[] = {
    "graphics.antialiasing", "graphics.hdri", "graphics.detail",
    "graphics.brightness",   "graphics.anisotropy", "graphics.view_distance"};

constexpr Choice kOnOff[] = {{"on", {"Oui", "On"}}, {"off", {"Non", "Off"}}};
constexpr Choice kPreset[] = {
    {"maximum", {"Maximum", "Maximum"}},
    {"game-defaults", {"Réglages du jeu", "Game settings"}}};
constexpr Choice kDisplayMode[] = {
    {"borderless", {"Sans bordure", "Borderless"}},
    {"windowed", {"Fenêtré", "Windowed"}},
    {"exclusive", {"Plein écran exclusif", "Exclusive full screen"}}};
constexpr Choice kResolution[] = {
    {"desktop", {"Celle de l'écran", "The screen's resolution"}}};
// The values of the preparer and the mod themselves (--antialias,
// TDUR_FRAME_CAP): passed as they are, never translated.
constexpr Choice kAntialiasing[] = {
    {"maximum", {"Maximum pris en charge", "Highest supported"}},
    {"2x", {"2x", "2x"}},
    {"none", {"Aucun", "Off"}}};
// TDUR_ANISOTROPY of the mod, as it is.
constexpr Choice kAnisotropy[] = {{"16", {"16x", "16x"}},
                                  {"8", {"8x", "8x"}},
                                  {"4", {"4x", "4x"}},
                                  {"off", {"Celui du jeu", "The game's own"}}};
// TDUR_VIEW_DISTANCE of the mod, as it is.
constexpr Choice kViewDistance[] = {
    {"off", {"Celle du jeu", "The game's own"}},
    {"1.5", {"1,5 fois plus loin", "1.5 times farther"}},
    {"2", {"2 fois plus loin", "2 times farther"}},
    {"3", {"3 fois plus loin", "3 times farther"}}};
// Game detail setting, corresponding to quality levels 2, 1 and 0.
constexpr Choice kDetail[] = {{"high", {"Élevé (maximum)", "High (maximum)"}},
                              {"medium", {"Moyen", "Medium"}},
                              {"low", {"Bas", "Low"}}};
// Game brightness, kept from the saved game by default (its
// maximum is the brightest picture, not the best one), or a level 0 to 10.
constexpr Choice kBrightness[] = {
    {"profile", {"Celle de votre partie", "Your saved game's"}},
    {"10", {"10 (la plus claire)", "10 (brightest)"}},
    {"9", {"9", "9"}},
    {"8", {"8", "8"}},
    {"7", {"7", "7"}},
    {"6", {"6", "6"}},
    {"5", {"5", "5"}},
    {"4", {"4", "4"}},
    {"3", {"3", "3"}},
    {"2", {"2", "2"}},
    {"1", {"1", "1"}},
    {"0", {"0 (la plus sombre)", "0 (darkest)"}}};
// The refresh rate is informational.
constexpr Choice kRefresh[] = {{"screen",
                                {"Le plus haut de l'écran (celui du bureau)",
                                 "The screen's highest (the desktop's)"}}};
constexpr Choice kFrameCap[] = {
    {"refresh", {"Fréquence de l'écran", "Display refresh rate"}},
    {"refresh-3",
     {"Écran VRR : juste sous sa fréquence",
      "VRR display: just below its rate"}},
    {"240", {"240 images par seconde", "240 frames per second"}},
    {"200", {"200 images par seconde", "200 frames per second"}},
    {"180", {"180 images par seconde", "180 frames per second"}},
    {"165", {"165 images par seconde", "165 frames per second"}},
    {"144", {"144 images par seconde", "144 frames per second"}},
    {"120", {"120 images par seconde", "120 frames per second"}},
    {"100", {"100 images par seconde", "100 frames per second"}},
    {"90", {"90 images par seconde", "90 frames per second"}},
    {"75", {"75 images par seconde", "75 frames per second"}},
    {"60", {"60 images par seconde", "60 frames per second"}},
    {"off", {"Sans plafond", "Uncapped"}}};
// The state of the panel at the start of the game; F9 changes it.
constexpr Choice kPanel[] = {{"off", {"Caché", "Hidden"}},
                             {"simple", {"Simple", "Simple"}},
                             {"full", {"Complet", "Full"}}};
// Values written by earlier versions, read under their present name.
struct LegacyValue {
    std::string_view option;
    std::string_view old_value;
    std::string_view value;
};
constexpr LegacyValue kLegacyValues[] = {
    {"graphics.antialiasing", "x2", "2x"},
    {"graphics.antialiasing", "off", "none"},
    {"display.frame_cap", "unlimited", "off"}};
constexpr Choice kHdrOutput[] = {{"off", {"Non", "Off"}},
                                 {"auto", {"Auto", "Auto"}}};
constexpr Choice kUpscaling[] = {{"off", {"Non", "Off"}},
                                 {"dlss", {"DLSS", "DLSS"}},
                                 {"fsr", {"FSR", "FSR"}}};
constexpr Choice kRayTracing[] = {
    {"off", {"Non", "Off"}},
    {"ray-tracing", {"Ray tracing", "Ray tracing"}},
    {"path-tracing", {"Path tracing", "Path tracing"}}};
constexpr Choice kBackground[] = {
    {"active", {"Continue", "Keeps running"}},
    {"original", {"Pause (d'origine)", "Pause (original)"}}};
constexpr Choice kFinishBand[] = {
    {"race", {"Comme en course", "As in the race"}},
    {"original", {"Comportement d'origine", "Original behaviour"}}};
constexpr Choice kPhysics[] = {
    {"on", {"90 Hz exacts", "Exactly 90 Hz"}},
    {"original", {"Comportement d'origine", "Original behaviour"}}};
// Codes of the game's text banks (DB_<CODE>.bnk), each named in its own
// language; only those the player's copy holds are offered.
constexpr Choice kGameLanguage[] = {
    {"fr", {"Français", "Français"}}, {"us", {"English", "English"}},
    {"ge", {"Deutsch", "Deutsch"}},   {"it", {"Italiano", "Italiano"}},
    {"sp", {"Español", "Español"}},   {"ja", {"日本語", "日本語"}},
    {"ko", {"한국어", "한국어"}},     {"ch", {"中文", "中文"}}};
constexpr Choice kUnits[] = {
    {"language",
     {"Celles de la langue du jeu (métriques sauf en anglais)",
      "Those of the game language (metric except in English)"}}};
constexpr Choice kGamepad[] = {
    {"auto", {"Comme la Xbox 360", "As on the Xbox 360"}}};
constexpr Choice kGlyphs[] = {{"auto", {"Modernes", "Modern"}},
                              {"xbox360", {"Xbox 360 (HD)", "Xbox 360 (HD)"}}};
constexpr Choice kWheel[] = {
    {"auto", {"Activé une fois réglé", "On once set up"}},
    {"off", {"Désactivé", "Off"}}};
constexpr Choice kDeadZone[] = {
    {"0", {"Aucune", "None"}}, {"5", {"5 %", "5%"}},    {"10", {"10 %", "10%"}},
    {"15", {"15 %", "15%"}},   {"20", {"20 %", "20%"}}, {"25", {"25 %", "25%"}},
    {"30", {"30 %", "30%"}}};
constexpr Choice kLauncherLanguage[] = {{"auto", {"Automatique", "Automatic"}},
                                        {"fr", {"Français", "Français"}},
                                        {"en", {"English", "English"}}};
constexpr Choice kInstallUpdates[] = {
    {"automatic", {"Automatiquement", "Automatically"}},
    {"ask", {"Me demander", "Ask me"}}};

constexpr TargetRule kNotApplicable{Availability::not_applicable, kNoReason,
                                    ""};

const OptionSpec kOptions[] = {
    // Graphics.
    {"graphics.preset",
     Section::graphics,
     {"Préréglage", "Preset"},
     {"Maximum règle tout au plus haut que la carte graphique prend en "
      "charge. Les préréglages bas à path tracing viendront avec le client "
      "natif.",
      "Maximum sets everything to the highest your graphics card supports. "
      "Low to path tracing presets come with the native client."},
     kPreset,
     "maximum",
     kWithPlay,
     kNativeComing,
     kPortComing},
    {"display.mode",
     Section::graphics,
     {"Mode d'affichage", "Display mode"},
     {"Sans bordure : plein écran à la définition du bureau, Alt+Tab "
      "instantané.",
      "Borderless: full screen at the desktop resolution, instant Alt+Tab."},
     kDisplayMode,
     "borderless",
     kWithPlay,
     kNativeComing,
     kPortComing},
    {"display.resolution",
     Section::graphics,
     {"Définition", "Resolution"},
     {"Par défaut, celle de l'écran principal de Windows. Seuls les modes "
      "réels de cet écran à sa fréquence sont proposés, sans les définitions "
      "virtuelles du pilote.",
      "By default, that of the main Windows screen. Only the real modes of "
      "that screen at its refresh rate are offered, without the driver's "
      "virtual resolutions."},
     kResolution,
     "desktop",
     kWithResolution,
     kNativeComing,
     kPortComing,
     false,
     false,
     true,
     {"Celle du jeu", "The game's"},
     {"L'écran n'a pas pu être lu : le jeu garde sa définition.",
      "The screen could not be read: the game keeps its resolution."}},
    {"display.refresh",
     Section::graphics,
     {"Taux d'actualisation", "Refresh rate"},
     {"Le jeu s'affiche à la fréquence de l'écran, la plus haute que le "
      "bureau utilise ; le plafond d'images la limite au besoin.",
      "The game shows at the screen's refresh rate, the highest the desktop "
      "uses; the frame cap limits it when needed."},
     kRefresh,
     "screen",
     kWithResolution,
     kNativeComing,
     kPortComing,
     false,
     true},
    {"graphics.antialiasing",
     Section::graphics,
     {"Anticrénelage", "Anti-aliasing"},
     {"Lisse les bords. Maximum : 4x si la carte graphique le rend, sinon "
      "2x. Appliqué à chaque lancement, partie déjà commencée comprise, à "
      "la hausse comme à la baisse.",
      "Smooths edges. Maximum: 4x when the graphics card renders it, else "
      "2x. Applied at every launch, saved game included, up or down."},
     kAntialiasing,
     "maximum",
     kWithGraphics,
     kNativeComing,
     kPortComing},
    {"graphics.hdri",
     Section::graphics,
     {"Éclairage HDRI du jeu", "Game HDRI lighting"},
     {"L'éclairage à haute dynamique du moteur d'origine (HDR dans les "
      "options du jeu). Appliqué à chaque lancement, partie déjà commencée "
      "comprise.",
      "The high dynamic range lighting of the original engine (HDR in the "
      "game's options). Applied at every launch, saved game included."},
     kOnOff,
     "on",
     kWithGraphics,
     kNativeComing,
     kPortComing},
    {"graphics.detail",
     Section::graphics,
     {"Niveau de détail", "Level of detail"},
     {"La distance d'affichage des objets et du décor. Élevé par défaut. "
      "Appliqué à chaque lancement, partie déjà commencée comprise.",
      "How far objects and scenery are drawn. High by default. Applied at "
      "every launch, saved game included."},
     kDetail,
     "high",
     kWithDetail,
     kNativeComing,
     kPortComing},
    {"graphics.brightness",
     Section::graphics,
     {"Luminosité", "Brightness"},
     {"Par défaut, celle de votre partie, réglée dans les options du jeu. Un "
      "niveau choisi ici la remplace à chaque lancement.",
      "By default, that of your saved game, set in the game's options. A "
      "level chosen here replaces it at every launch."},
     kBrightness,
     "profile",
     kWithDetail,
     kNativeComing,
     kPortComing},
    {"graphics.anisotropy",
     Section::graphics,
     {"Filtrage des textures", "Texture filtering"},
     {"Garde la route et les façades nettes au loin (filtrage anisotrope). Le "
      "jeu d'origine n'a pas ce réglage.",
      "Keeps roads and walls sharp far ahead (anisotropic filtering). The "
      "original game has no such setting."},
     kAnisotropy,
     "16",
     kWithTextureFilter,
     kNativeComing,
     kPortComing},
    {"graphics.view_distance",
     Section::graphics,
     {"Distance d'affichage", "View distance"},
     {"Garde les objets et leurs détails visibles plus loin que le maximum du "
      "jeu d'origine. Coûte cher : presque la moitié des images par seconde à "
      "2 fois, sur notre PC d'essai.",
      "Keeps objects and their detail visible farther than the original "
      "game's maximum. Costly: almost half the frame rate at 2 times, on our "
      "test PC."},
     kViewDistance,
     "off",
     kWithViewDistance,
     kNativeComing,
     kPortComing},
    {"display.frame_cap",
     Section::graphics,
     {"Plafond d'images", "Frame cap"},
     {"Limite le nombre d'images par seconde. Choisissez « Écran VRR » avec "
      "FreeSync, G-SYNC ou Adaptive-Sync : 3 images sous la fréquence de "
      "l'écran.",
      "Limits the number of frames per second. Choose \"VRR display\" with "
      "FreeSync, G-SYNC or Adaptive-Sync: 3 frames below the refresh rate."},
     kFrameCap,
     "refresh",
     kWithFrameCap,
     kNativeComing,
     kPortComing},
    {"display.performance_panel",
     Section::graphics,
     {"Panneau de performances", "Performance panel"},
     {"Images par seconde, mémoire vidéo et ce qui limite le jeu. En jeu, F9 "
      "change de vue et Maj+F9 enregistre un rapport.",
      "Frames per second, video memory and what limits the game. In the game, "
      "F9 changes the view and Shift+F9 saves a report."},
     kPanel,
     "off",
     kWithPanel,
     kNativeComing,
     kPortComing},
    {"display.direct",
     Section::graphics,
     {"Rendu D3D12 direct (essai)", "Direct D3D12 rendering (trial)"},
     {"Exploite mieux le processeur. Prépare les programmes localement ; en "
      "cas d'échec, le rendu habituel reste actif.",
      "Makes better use of the processor. Prepares shaders locally; keeps the "
      "usual renderer if that fails."},
     kOnOff,
     "off",
     {Availability::needs_capability, kNextPlayer, "direct-cache"},
     kNativeComing,
     kPortComing},
    {"display.hdr_output",
     Section::graphics,
     {"Sortie HDR", "HDR output"},
     {"Image HDR sur un écran HDR.", "HDR picture on an HDR display."},
     kHdrOutput,
     "off",
     kRetailImpossible,
     kNativeComing,
     kPortComing},
    {"graphics.upscaling",
     Section::graphics,
     {"DLSS et FSR", "DLSS and FSR"},
     {"Mise à l'échelle et génération d'images de NVIDIA et d'AMD.",
      "NVIDIA and AMD upscaling and frame generation."},
     kUpscaling,
     "off",
     kRetailImpossible,
     kNativeComing,
     kPortComing},
    {"graphics.ray_tracing",
     Section::graphics,
     {"Ray tracing", "Ray tracing"},
     {"Éclairage et reflets calculés par lancer de rayons.",
      "Lighting and reflections computed by ray tracing."},
     kRayTracing,
     "off",
     kRetailImpossible,
     kNativeComing,
     kPortComing},
    // Gameplay.
    {"gameplay.native",
     Section::gameplay,
     {"Version 64 bits (essai)", "64-bit version (trial)"},
     {"Conduite libre sur une copie de profil. Aucun enregistrement. "
      "Les réglages du jeu d'origine ne sont pas appliqués.",
      "Free drive with a profile copy. No saving. Original game settings "
      "do not apply."},
     kOnOff,
     "off",
     {Availability::needs_capability, kNextPlayer, "native-client"},
     kNativeComing,
     kPortComing},
    {"gameplay.background",
     Section::gameplay,
     {"Jeu hors focus", "Game out of focus"},
     {"Le jeu continue quand sa fenêtre n'est plus au premier plan.",
      "The game keeps running when its window is not in front."},
     kBackground,
     "active",
     kWithPlay,
     kNativeComing,
     kNotApplicable},
    {"gameplay.finish_band",
     Section::gameplay,
     {"Boîte automatique après l'arrivée",
      "Automatic gearbox after the finish"},
     {"La boîte garde son comportement de course après la ligne d'arrivée.",
      "The gearbox keeps its race behaviour after the finish line."},
     kFinishBand,
     "race",
     {Availability::needs_capability, kNotInMod, "finish-band"},
     kNativeComing,
     kPortComing},
    {"gameplay.physics_90hz",
     Section::gameplay,
     {"Pas physique", "Physics step"},
     {"90 pas par seconde exactement, comme sur Xbox 360.",
      "Exactly 90 steps per second, as on the Xbox 360."},
     kPhysics,
     "on",
     kRetailComing,
     kNativeComing,
     kNotApplicable},
    {"gameplay.language",
     Section::gameplay,
     {"Langue du jeu", "Game language"},
     {"Par défaut, la première de vos langues préférées de Windows que votre "
      "copie du jeu contient. S'applique sûrement à un nouveau profil ; sur "
      "un profil déjà créé, pas encore garanti avec le jeu PC 1.66 A.",
      "By default, the first of your preferred Windows languages that your "
      "copy of the game holds. Reliably applies to a new profile; on a "
      "profile already made, not yet guaranteed with the PC 1.66 A game."},
     kGameLanguage,
     "us",
     kWithLanguage,
     kNativeComing,
     kPortComing,
     false,
     false,
     true,
     {"Celle de l'installation", "The installation's"},
     {"Les langues de votre copie du jeu n'ont pas pu être lues : le jeu "
      "garde celle de son installation.",
      "The languages of your game copy could not be read: the game keeps the "
      "one it was installed in."}},
    {"gameplay.units",
     Section::gameplay,
     {"Unités", "Units"},
     {"Le jeu PC 1.66 A tire les unités de sa langue : impériales en "
      "anglais, métriques dans toutes les autres.",
      "The PC 1.66 A game takes its units from its language: imperial in "
      "English, metric in every other."},
     kUnits,
     "language",
     kAvailable,
     kNativeComing,
     kPortComing,
     false,
     true},
    // Controls.
    {"controls.gamepad",
     Section::controls,
     {"Manette", "Controller"},
     {"Les commandes de la manette sont celles de la Xbox 360, sans rien "
      "régler.",
      "The controller uses the Xbox 360 assignment, with nothing to set."},
     kGamepad,
     "auto",
     kWithPlay,
     kNativeComing,
     kPortComing},
    {"controls.rumble",
     Section::controls,
     {"Vibrations", "Vibration"},
     {"Les vibrations de la manette, comme sur Xbox 360.",
      "Controller vibration, as on the Xbox 360."},
     kOnOff,
     "on",
     kWithPlay,
     kNativeComing,
     kPortComing},
    {"controls.glyphs",
     Section::controls,
     {"Icônes des boutons", "Button icons"},
     {"Le style des boutons avec une manette Xbox. Une manette PlayStation "
      "garde les siens.",
      "The button style with an Xbox controller. A PlayStation controller "
      "keeps its own."},
     kGlyphs,
     "auto",
     {Availability::needs_capability, kNotInMod, "button-glyphs"},
     kNativeComing,
     kPortComing},
    {"controls.wheel",
     Section::controls,
     {"Volant", "Wheel"},
     {"Volant, pédales et levier de vitesses, à régler sur la page Volant. La "
      "manette et le clavier restent actifs.",
      "Wheel, pedals and shifter, set up on the Wheel page. The controller "
      "and the keyboard keep working."},
     kWheel,
     "auto",
     {Availability::needs_capability, kNextPlayer, "wheel"},
     kNativeComing,
     kPortComing},
    {"controls.dead_zone_left",
     Section::controls,
     {"Zone morte du stick gauche", "Left stick dead zone"},
     {"Pour un stick qui bouge tout seul. Aucune par défaut.",
      "For a stick that drifts. None by default."},
     kDeadZone,
     "0",
     kRetailComing,
     kNativeComing,
     kPortComing},
    {"controls.dead_zone_right",
     Section::controls,
     {"Zone morte du stick droit", "Right stick dead zone"},
     {"Pour un stick qui bouge tout seul. Aucune par défaut.",
      "For a stick that drifts. None by default."},
     kDeadZone,
     "0",
     kRetailComing,
     kNativeComing,
     kPortComing},
    // Launcher preferences.
    {"launcher.language",
     Section::preferences,
     {"Langue du lanceur", "Launcher language"},
     {"Automatique : la première de vos langues préférées de Windows que le "
      "lanceur connaît (français ou anglais), sinon la langue d'affichage.",
      "Automatic: the first of your preferred Windows languages the launcher "
      "knows (French or English), else the display language."},
     kLauncherLanguage,
     "auto",
     kAvailable,
     kAvailable,
     kAvailable,
     true},
    {"launcher.check_updates",
     Section::preferences,
     {"Rechercher les mises à jour à l'ouverture",
      "Check for updates on start"},
     {"Les mises à jour sont signées et vérifiées avant d'être installées.",
      "Updates are signed and verified before they are installed."},
     kOnOff,
     "on",
     kAvailable,
     kAvailable,
     kAvailable,
     true},
    {"launcher.install_updates",
     Section::preferences,
     {"Installer les mises à jour", "Install updates"},
     {"Automatiquement : téléchargées puis installées sans attendre, jamais "
      "pendant le jeu.",
      "Automatically: downloaded and installed at once, never while "
      "playing."},
     kInstallUpdates,
     "automatic",
     kAvailable,
     kAvailable,
     kAvailable,
     true},
    {"launcher.close_on_play",
     Section::preferences,
     {"Fermer le lanceur quand le jeu démarre", "Close the launcher on play"},
     {"Le lanceur se ferme et ne s'affiche jamais pendant le jeu.",
      "The launcher closes and never shows while playing."},
     kOnOff,
     "on",
     kWithPlay,
     kWithPlay,
     kWithPlay,
     true},
    {"launcher.discord_status",
     Section::preferences,
     {"Statut Discord", "Discord status"},
     {"Quand Discord est ouvert, vos amis y voient ce que vous faites en jeu "
      "et la voiture que vous conduisez ; jamais votre profil, un lieu ni "
      "votre argent.",
      "When Discord runs, your friends see there what you do in the game and "
      "the car you drive; never your profile, a place or your money."},
     kOnOff,
     "on",
     kWithDiscord,
     kWithDiscord,
     kWithDiscord,
     true},
    {"launcher.play_on_open",
     Section::preferences,
     {"Jouer dès l'ouverture", "Play on start"},
     {"S'il n'y a rien à mettre à jour, le jeu démarre après 5 secondes "
      "annulables.",
      "When there is nothing to update, the game starts after 5 seconds you "
      "can cancel."},
     kOnOff,
     "off",
     kLauncherComing,
     kLauncherComing,
     kLauncherComing,
     true},
};

// A value of the option. With choices known at run time, any short plain
// value is kept: the choices offered on this computer decide.
bool is_value_of(const OptionSpec& option, std::string_view value) {
    if (option.runtime_choices)
        return !value.empty() && value.size() <= 32 &&
               std::all_of(value.begin(), value.end(), [](char c) {
                   return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                          c == '-';
               });
    return std::any_of(
        option.choices.begin(), option.choices.end(),
        [&](const Choice& choice) { return choice.value == value; });
}

} // namespace

std::string_view target_id(Target target) {
    switch (target) {
    case Target::retail_166a:
        return "retail-166a";
    case Target::native_x64:
        return "native-x64";
    case Target::x360_port:
        return "x360-port";
    }
    return "unknown";
}

const TargetRule& OptionSpec::rule(Target target) const {
    switch (target) {
    case Target::native_x64:
        return native;
    case Target::x360_port:
        return x360;
    case Target::retail_166a:
        break;
    }
    return retail;
}

std::span<const OptionSpec> option_table() { return kOptions; }

const OptionSpec* find_option(std::string_view id) {
    for (const auto& option : kOptions) {
        if (option.id == id)
            return &option;
    }
    return nullptr;
}

bool Capabilities::has(std::string_view name) const {
    return std::find(names.begin(), names.end(), name) != names.end();
}

namespace {

// The choices this computer gave for an option, nothing without them.
const std::vector<RuntimeChoice>* found_choices(const OptionSpec& option,
                                                const Capabilities& found) {
    const auto entry = found.choices.find(option.id);
    if (entry == found.choices.end() || entry->second.empty())
        return nullptr;
    return &entry->second;
}

} // namespace

std::vector<Choice> choices_of(const OptionSpec& option,
                               const Capabilities& capabilities) {
    std::vector<Choice> offered;
    if (!option.runtime_choices) {
        offered.assign(option.choices.begin(), option.choices.end());
        return offered;
    }
    const auto* found = found_choices(option, capabilities);
    if (found == nullptr) {
        // Never the table's whole list: the copy may lack a language, the
        // screen a mode.
        offered.push_back({option.default_value, option.unknown_value});
        return offered;
    }
    for (const auto& choice : *found)
        offered.push_back({choice.value, {choice.fr, choice.en}});
    return offered;
}

std::string effective_value(const OptionSpec& option,
                            const OptionValues& values,
                            const Capabilities& capabilities) {
    const auto offered = choices_of(option, capabilities);
    const auto among = [&](std::string_view value) {
        return std::any_of(
            offered.begin(), offered.end(),
            [&](const Choice& choice) { return choice.value == value; });
    };
    // A value the player chose comes first; the table's default never hides
    // the default found on this computer.
    if (const auto stored = values.stored(option); stored && among(*stored))
        return std::string(*stored);
    if (const auto found = capabilities.defaults.find(option.id);
        found != capabilities.defaults.end() && among(found->second))
        return found->second;
    if (among(option.default_value) || offered.empty())
        return std::string(option.default_value);
    return std::string(offered.front().value);
}

OptionState option_state(const OptionSpec& option, Target target,
                         const Capabilities& capabilities) {
    const auto& rule = option.rule(target);
    switch (rule.availability) {
    case Availability::available:
        break;
    case Availability::needs_capability:
        if (!capabilities.has(rule.capability))
            return {false, rule.reason};
        break;
    case Availability::coming:
    case Availability::impossible:
    case Availability::not_applicable:
        return {false, rule.reason};
    }
    if (option.runtime_choices &&
        found_choices(option, capabilities) == nullptr)
        return {false, option.unknown_reason};
    return {true, kNoReason};
}

OptionState option_state(const OptionSpec& option, Target target,
                         const Capabilities& capabilities,
                         const OptionValues& values) {
    auto state = option_state(option, target, capabilities);
    if (!state.enabled)
        return state;
    const auto* preset = find_option("graphics.preset");
    if (preset != nullptr && values.value(*preset) == "game-defaults" &&
        std::find(std::begin(kUnderPreset), std::end(kUnderPreset),
                  option.id) != std::end(kUnderPreset))
        return {false, kGamePreset};
    return state;
}

OptionValues OptionValues::read(std::string_view json_text,
                                std::string& error) {
    OptionValues result;
    const auto parsed = json::parse(json_text, {64 * 1024, 4});
    if (!parsed.value || parsed.value->kind != json::Value::Kind::object) {
        error = "options file is not a JSON object";
        return result;
    }
    const auto* schema = json::find(*parsed.value, "schema");
    const auto* values = json::find(*parsed.value, "values");
    if (schema == nullptr ||
        json::as_unsigned(*schema) != std::optional<std::uint64_t>(1) ||
        values == nullptr || values->kind != json::Value::Kind::object) {
        error = "options file has no schema 1 values";
        return result;
    }
    for (const auto& member : values->members) {
        const auto text = json::as_string(member.value);
        if (!text || member.key.size() > 64 || text->size() > 256) {
            ++result.ignored_;
            continue;
        }
        if (find_option(member.key) != nullptr) {
            std::string value(*text);
            for (const auto& legacy : kLegacyValues) {
                if (legacy.option == member.key && legacy.old_value == value)
                    value = legacy.value;
            }
            result.values_.emplace(member.key, std::move(value));
        } else {
            result.unknown_.emplace(member.key, std::string(*text));
        }
    }
    return result;
}

std::string OptionValues::write() const {
    std::map<std::string, std::string, std::less<>> all = unknown_;
    for (const auto& [key, value] : values_)
        all[key] = value;
    std::string text = "{\n  \"schema\": 1,\n  \"values\": {";
    bool first = true;
    for (const auto& [key, value] : all) {
        text += first ? "\n    " : ",\n    ";
        text += json::quote(key);
        text += ": ";
        text += json::quote(value);
        first = false;
    }
    text += all.empty() ? "}\n}\n" : "\n  }\n}\n";
    return text;
}

std::string_view OptionValues::value(const OptionSpec& option) const {
    return stored(option).value_or(option.default_value);
}

std::optional<std::string_view>
OptionValues::stored(const OptionSpec& option) const {
    const auto found = values_.find(option.id);
    if (found != values_.end() && is_value_of(option, found->second))
        return std::string_view(found->second);
    return std::nullopt;
}

bool OptionValues::set(std::string_view id, std::string_view value) {
    const auto* option = find_option(id);
    if (option == nullptr || !is_value_of(*option, value))
        return false;
    values_[std::string(id)] = std::string(value);
    return true;
}

namespace {

// "<width>x<height>" within the sizes the player mode accepts.
bool admitted_size_text(std::string_view text) {
    const auto x = text.find('x');
    if (x == std::string_view::npos)
        return false;
    const auto number = [](std::string_view digits, unsigned& out) {
        if (digits.empty() || digits.size() > 5 || digits.front() == '0')
            return false;
        out = 0;
        for (const char c : digits) {
            if (c < '0' || c > '9')
                return false;
            out = out * 10 + static_cast<unsigned>(c - '0');
        }
        return true;
    };
    unsigned width = 0;
    unsigned height = 0;
    return number(text.substr(0, x), width) &&
           number(text.substr(x + 1), height) && admitted_size(width, height);
}

} // namespace

std::vector<ResolvedOption> resolve_for(Target target,
                                        const OptionValues& values,
                                        const Capabilities& capabilities) {
    std::vector<ResolvedOption> resolved;
    for (const auto& option : kOptions) {
        if (option.launcher_preference || option.information ||
            !option_state(option, target, capabilities, values).enabled)
            continue;
        auto value = effective_value(option, values, capabilities);
        // The target always receives a size: never "desktop", which would
        // leave it to guess the screen, and never one it would refuse.
        if (option.id == "display.resolution") {
            if (value == "desktop")
                value = capabilities.screen_size;
            if (!admitted_size_text(value))
                continue;
        }
        if (option.id == "gameplay.native") {
            if (value == "on")
                return {{option.id, std::move(value)}};
            continue;
        }
        if (option.id == "display.direct" && value != "on")
            continue;
        resolved.push_back({option.id, std::move(value)});
    }
    return resolved;
}

std::vector<std::string_view>
retained_options(Target target, const OptionValues& values,
                 const Capabilities& capabilities) {
    const auto passed = resolve_for(target, values, capabilities);
    std::vector<std::string_view> retained;
    for (const auto& option : kOptions) {
        if (option.launcher_preference || option.information)
            continue;
        const auto& rule = option.rule(target);
        const bool reachable =
            rule.availability == Availability::available ||
            (rule.availability == Availability::needs_capability &&
             capabilities.has(rule.capability));
        if ((option.id == "display.direct" || option.id == "gameplay.native") &&
            values.value(option) == "off")
            continue;
        if (reachable && std::none_of(passed.begin(), passed.end(),
                                      [&](const ResolvedOption& resolved) {
                                          return resolved.id == option.id;
                                      }))
            retained.push_back(option.id);
    }
    return retained;
}

std::vector<std::string_view>
changed_since(std::span<const ResolvedOption> options,
              const std::map<std::string, std::string, std::less<>>& last) {
    std::vector<std::string_view> changed;
    for (const auto& option : options) {
        const auto found = last.find(option.id);
        if (found != last.end() && found->second != option.value)
            changed.push_back(option.id);
    }
    return changed;
}

namespace {

std::string
target_options_text(Target target, std::span<const ResolvedOption> options,
                    std::optional<std::span<const std::string_view>> changed) {
    std::string text = "{\n  \"schema\": 1,\n  \"target\": ";
    text += json::quote(target_id(target));
    text += ",\n  \"options\": {";
    for (std::size_t i = 0; i < options.size(); ++i) {
        text += i == 0 ? "\n    " : ",\n    ";
        text += json::quote(options[i].id);
        text += ": ";
        text += json::quote(options[i].value);
    }
    text += options.empty() ? "}" : "\n  }";
    if (changed) {
        // Changes since the last successful launch: when the game copy is
        // already made, the player applies only these.
        text += ",\n  \"changed\": [";
        for (std::size_t i = 0; i < changed->size(); ++i) {
            text += i == 0 ? "" : ", ";
            text += json::quote((*changed)[i]);
        }
        text += "]";
    }
    text += "\n}\n";
    return text;
}

} // namespace

std::string write_target_options(Target target,
                                 std::span<const ResolvedOption> options) {
    return target_options_text(target, options, std::nullopt);
}

std::string write_target_options(Target target,
                                 std::span<const ResolvedOption> options,
                                 std::span<const std::string_view> changed) {
    return target_options_text(target, options, changed);
}

} // namespace tdur::launcher
