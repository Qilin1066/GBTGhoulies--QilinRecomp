// What the iPad's and iPhone's app says before and after the game, outside
// the settings menu (which has its own languages): the messages of ios.cpp
// and host/ios_main.cpp, in the device's language. {0} is the game's name,
// {1} what the message is about. Plain UTF-8, shown by UIKit's own font.
// settings_tests.cpp checks that every language has them all.
#pragma once

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>

namespace qilin::platform {

enum class IosText : uint8_t { NoDisc, NoDiscMore, SeveralDiscs, SeveralDiscsMore, AppFolder, CheckAgain, Quit, OnIpad, OnIphone, LogIs, Stopped, StoppedBefore, NoStart, Froze, Count };

inline constexpr const char* kIosLanguages[] = {"en", "de", "fr", "es", "it", "ja", "ko", "zh"};

inline constexpr const char* kIosTexts[][std::size(kIosLanguages)] = {
    {"No game data", "Keine Spieldaten", "Pas de données du jeu", "No hay datos del juego", "Nessun dato del gioco", "ゲームのデータがありません", "게임 데이터가 없습니다", "沒有遊戲資料"},
    {"No game data here yet. {0} is played from your own disc: put its image (.iso), or the folder you extracted it into (with default.xbe and "
     "the bundles, demand and xwavebank folders), in this app's folder. The Mac app's \"Play on iPad\" copies it there; or use the Files app "
     "({1}, {0}). Then press Check again.",
     "Hier sind noch keine Spieldaten. {0} wird von deiner eigenen Disc gespielt: Lege ihr Image (.iso) oder den Ordner, in den du sie entpackt "
     "hast (mit default.xbe und den Ordnern bundles, demand und xwavebank), in den Ordner dieser App. „Play on iPad“ in der Mac-App kopiert sie "
     "dorthin; oder nimm die App „Dateien“ ({1}, {0}). Tippe dann auf „Erneut prüfen“.",
     "Pas encore de données du jeu ici. {0} se joue depuis votre propre disque : mettez son image (.iso), ou le dossier où vous l'avez extrait "
     "(avec default.xbe et les dossiers bundles, demand et xwavebank), dans le dossier de cette app. « Play on iPad » de l'app Mac l'y copie ; "
     "ou utilisez l'app Fichiers ({1}, {0}). Touchez ensuite Vérifier à nouveau.",
     "Aún no hay datos del juego aquí. {0} se juega desde tu propio disco: pon su imagen (.iso), o la carpeta donde lo extrajiste (con default.xbe "
     "y las carpetas bundles, demand y xwavebank), en la carpeta de esta app. «Play on iPad» de la app para Mac la copia ahí; o usa la app Archivos "
     "({1}, {0}). Después toca Comprobar de nuevo.",
     "Qui non ci sono ancora dati del gioco. {0} si gioca dal tuo disco: metti la sua immagine (.iso), o la cartella in cui l'hai estratto (con "
     "default.xbe e le cartelle bundles, demand e xwavebank), nella cartella di questa app. «Play on iPad» dell'app per Mac la copia lì; oppure usa "
     "l'app File ({1}, {0}). Poi tocca Controlla di nuovo.",
     "まだゲームのデータがありません。{0} はお持ちのディスクからプレイします。ディスクのイメージ (.iso)、または展開したフォルダ (default.xbe と bundles、demand、"
     "xwavebank フォルダが入ったもの) を、このアプリのフォルダに入れてください。Mac 版アプリの「Play on iPad」でコピーするか、ファイルアプリ ({1}、{0}) を使います。"
     "その後「もう一度確認」を押してください。",
     "아직 게임 데이터가 없습니다. {0}은(는) 가지고 있는 디스크로 플레이합니다. 디스크 이미지(.iso)나 추출한 폴더(default.xbe와 bundles, demand, xwavebank "
     "폴더가 있는 것)를 이 앱의 폴더에 넣으세요. Mac 앱의 'Play on iPad'로 복사하거나 파일 앱({1}, {0})을 사용하세요. 그런 다음 '다시 확인'을 누르세요.",
     "這裡還沒有遊戲資料。{0} 從你自己的光碟遊玩：請將光碟映像檔（.iso），或解壓縮後的資料夾（內有 default.xbe 以及 bundles、demand、xwavebank 資料夾），"
     "放入此 App 的檔案夾。Mac 版 App 的「Play on iPad」會複製過去；也可使用「檔案」App（{1}、{0}）。然後按「再檢查一次」。"},
    {"More than one game disc", "Mehr als eine Spieldisc", "Plusieurs disques du jeu", "Más de un disco del juego", "Più di un disco del gioco", "ゲームのディスクが複数あります", "게임 디스크가 여러 개 있습니다", "有多個遊戲光碟"},
    {"There's more than one game disc in this app's folder: {1}. Leave only one there (the Files app), then press Check again.",
     "Im Ordner dieser App ist mehr als eine Spieldisc: {1}. Lass nur eine dort (App „Dateien“) und tippe dann auf „Erneut prüfen“.",
     "Il y a plusieurs disques du jeu dans le dossier de cette app : {1}. N'en laissez qu'un (app Fichiers), puis touchez Vérifier à nouveau.",
     "Hay más de un disco del juego en la carpeta de esta app: {1}. Deja solo uno (app Archivos) y toca Comprobar de nuevo.",
     "Nella cartella di questa app c'è più di un disco del gioco: {1}. Lasciane uno solo (app File), poi tocca Controlla di nuovo.",
     "このアプリのフォルダにゲームのディスクが複数あります: {1}。ファイルアプリで 1 つだけ残し、「もう一度確認」を押してください。",
     "이 앱의 폴더에 게임 디스크가 여러 개 있습니다: {1}. 파일 앱에서 하나만 남긴 뒤 '다시 확인'을 누르세요.",
     "此 App 的檔案夾中有多個遊戲光碟：{1}。請在「檔案」App 中只保留一個，然後按「再檢查一次」。"},
    {"(the app's folder itself)", "(der Ordner der App selbst)", "(le dossier de l'app lui-même)", "(la propia carpeta de la app)", "(la cartella stessa dell'app)", "(アプリのフォルダ自体)", "(앱 폴더 자체)", "（App 的檔案夾本身）"},
    {"Check again", "Erneut prüfen", "Vérifier à nouveau", "Comprobar de nuevo", "Controlla di nuovo", "もう一度確認", "다시 확인", "再檢查一次"},
    {"Quit", "Beenden", "Quitter", "Salir", "Esci", "終了", "종료", "結束"},
    {"On My iPad", "Auf meinem iPad", "Sur mon iPad", "En mi iPad", "Su iPad", "このiPad内", "나의 iPad", "我的 iPad"},
    {"On My iPhone", "Auf meinem iPhone", "Sur mon iPhone", "En mi iPhone", "Su iPhone", "このiPhone内", "나의 iPhone", "我的 iPhone"},
    {"The log is in the Files app: {1}.", "Das Protokoll ist in der App „Dateien“: {1}.", "Le journal est dans l'app Fichiers : {1}.",
     "El registro está en la app Archivos: {1}.", "Il registro è nell'app File: {1}.", "ログはファイルアプリにあります: {1}。", "로그는 파일 앱에 있습니다: {1}.", "記錄檔在「檔案」App 中：{1}。"},
    {"{0} stopped", "{0} wurde beendet", "{0} s'est arrêté", "{0} se ha detenido", "{0} si è fermato", "{0} が停止しました", "{0}이(가) 중지되었습니다", "{0} 已停止"},
    {"{0} stopped last time", "{0} wurde beim letzten Mal beendet", "{0} s'est arrêté la dernière fois", "{0} se detuvo la última vez",
     "{0} si è fermato l'ultima volta", "前回 {0} が停止しました", "지난번에 {0}이(가) 중지되었습니다", "{0} 上次停止了"},
    {"The game couldn't start ({1}).", "Das Spiel konnte nicht starten ({1}).", "Le jeu n'a pas pu démarrer ({1}).", "El juego no pudo iniciarse ({1}).",
     "Il gioco non è riuscito ad avviarsi ({1}).", "ゲームを開始できませんでした ({1})。", "게임을 시작할 수 없었습니다({1}).", "遊戲無法啟動（{1}）。"},
    {"The game froze: its picture stood still for 15 seconds or more, until the app was closed.",
     "Das Spiel ist eingefroren: Das Bild stand 15 Sekunden oder länger still, bis die App geschlossen wurde.",
     "Le jeu s'est figé : l'image est restée immobile 15 secondes ou plus, jusqu'à la fermeture de l'app.",
     "El juego se congeló: la imagen estuvo parada 15 segundos o más, hasta que se cerró la app.",
     "Il gioco si è bloccato: l'immagine è rimasta ferma per 15 secondi o più, finché l'app non è stata chiusa.",
     "ゲームが固まりました。アプリが閉じられるまで、画面が 15 秒以上止まっていました。", "게임이 멈췄습니다. 앱이 종료될 때까지 화면이 15초 이상 움직이지 않았습니다.",
     "遊戲當住了：畫面停住 15 秒以上，直到 App 關閉為止。"},
};
static_assert(std::size(kIosTexts) == size_t(IosText::Count));

// `language`: SDL_Locale's, "de"; one that isn't here is English.
inline std::string ios_text(IosText which, std::string_view language, std::string_view name = {}, std::string_view about = {}) {
    size_t column = 0;
    for (size_t i = 0; i < std::size(kIosLanguages); ++i)
        if (language == kIosLanguages[i]) column = i;
    const std::string_view text = kIosTexts[size_t(which)][column];
    std::string out;
    for (size_t at = 0; at < text.size(); ++at) {
        const std::string_view rest = text.substr(at);
        if (rest.starts_with("{0}")) out += name, at += 2;
        else if (rest.starts_with("{1}")) out += about, at += 2;
        else out += text[at];
    }
    return out;
}

}  // namespace qilin::platform
