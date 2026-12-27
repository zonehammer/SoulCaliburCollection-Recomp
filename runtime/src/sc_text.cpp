// SoulCalibur IV and V: the games' text without the console's names.
//
// Both games look every line up through one function: a table of lines (a count, offsets, then
// the lines, UTF-8) and a number. Its answer is swapped here when it names the console, its
// online service or its dashboard; the disc's files stay as they are. Codes such as $Q19/ (a
// button's picture) and $P1/ (a size) are left alone.
// SCC_NO_TEXT_PATCH=1: the games' own words. SCC_TEXT_LIST=<file>: every line shown, once each.
#include "game.h"
#if GAME_SC
#include "log.h"
#include "memory.h"
#include "options.h"
#include "ppc_context.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>

namespace
{
    struct Swap { const char* from; const char* to; };

    // In order: the longer ones first. The console's own spelling varies ("LIVE", "Live").
    constexpr Swap kEnglish[] = {
        { "the Xbox LIVE Marketplace", "the online store" }, { "from Xbox LIVE Marketplace", "from the online store" },
        { "Xbox LIVE Marketplace", "Online Store" }, { "Xbox LIVE Gold Membership", "online membership" },
        { "Xbox LIVE Party", "Party" }, { "Xbox LIVE server", "the online server" },
        { "Xbox 360 console", "PC" }, { "your console", "your PC" }, { "the console", "the PC" }, { "turn off the system", "turn off the PC" },
        { "your system's settings", "your PC's settings" },
        { "corrupt data from the Xbox Dashboard", "corrupt data from the save folder" }, { "deleted from the Xbox Dashboard", "deleted from the save folder" },
        { "in the Xbox dashboard", "in the settings" },
        { "Unable to connect to Xbox LIVE", "Unable to connect" }, { "Failed to connect to Xbox LIVE", "Failed to connect" },
        { "connect to Xbox LIVE", "go online" }, { "Disconnected from Xbox LIVE", "Disconnected" },
        { "signed in to Xbox LIVE", "signed in online" }, { "signed into Xbox LIVE", "signed in online" }, { "signed into access Xbox LIVE related", "signed in to use online" },
        { "cannot access to Xbox LIVE", "cannot go online" }, { "during Xbox LIVE", "during online" }, { "Your Xbox LIVE", "your online" }, { "your Xbox LIVE", "your online" },
        { "to Xbox LIVE menu", "to the online menu" }, { "in Xbox LIVE matches", "in online matches" },
        { "Play with other players on Xbox LIVE", "Play with other players online" },
        { "on Xbox LIVE", "online" }, { "in Xbox LIVE", "online" }, { "through Xbox LIVE", "online" }, { "Xbox LIVE", "Online" },
        { "currentgamer profile", "current player profile" }, { "gamer profile", "player profile" }, { "Gamer Profile", "Player Profile" },
        { "gamer card", "player card" }, { "Gamer Card", "Player Card" }, { "Gamertag", "Player Name" },
    };
    constexpr Swap kJapanese[] = {
        { "Xbox LIVE マーケットプレース", "オンラインストア" }, { "Xbox LIVE パーティー", "パーティー" },
        { "別途Xbox ダッシュボードから登録", "別途設定から登録" }, { "Xbox ダッシュボード", "セーブフォルダー" },
        { "Xbox LIVE 機能", "オンライン機能" }, { "Xbox LIVEサーバー", "オンラインサーバー" }, { "Xbox LIVEサーバ", "オンラインサーバ" },
        { "Xbox LIVE", "オンライン" }, { "本体の電源", "PCの電源" }, { "本体の設定", "PCの設定" },
        { "ゲーマー プロフィール", "プレイヤー プロフィール" }, { "ゲーマー カード", "プレイヤー カード" },
    };
    constexpr Swap kGerman[] = {
        { "vom Xbox LIVE-Marktplatz", "vom Online-Shop" }, { "beim Xbox LIVE-Marktplatz", "beim Online-Shop" },
        { "Xbox LIVE Marketplatz", "Online-Shop" }, { "Xbox LIVE-Marktplatz", "Online-Shop" },
        { "Xbox LIVE Gold-Mitgliedschaft", "Online-Mitgliedschaft" }, { "Xbox LIVE Party", "Party" },
        { "deine Xbox 360 Konsole", "deinen PC" }, { "die Xbox 360 Konsole", "den PC" }, { "noch Xbox 360 Konsole", "noch den PC" }, { "noch Xbox360 Konsole", "noch den PC" },
        { "Xbox 360 Konsole", "PC" }, { "Bitte die Konsole nicht", "Bitte den PC nicht" },
        { "in der Xbox Steuerung", "im Speicherordner" }, { "über die Xbox Steuerung gelöscht", "im Speicherordner gelöscht" }, { "über die Xbox Steuerung", "in den Einstellungen" },
        { "zum Menü von Xbox LIVE", "zum Online-Menü" }, { "Der Xbox LIVE-Service", "Der Online-Dienst" }, { "keine Xbox LIVE-Berechtigung", "keine Online-Berechtigung" },
        { "dich bei Xbox LIVE anmelden", "dich online anmelden" }, { "bei Xbox LIVE", "online" }, { "auf Xbox LIVE", "online" }, { "über Xbox LIVE", "online" }, { "Über Xbox LIVE", "Online" },
        { "zu Xbox LIVE", "zum Online-Dienst" }, { "mit Xbox LIVE", "mit dem Internet" }, { "In Xbox LIVE-", "In Online-" }, { "Du kannst Xbox LIVE", "Du kannst den Online-Modus" },
        { "Xbox LIVE-Menu", "Online-Menü" }, { "Xbox LIVE Menü", "Online-Menü" }, { "Xbox LIVE Spielzeit", "Online-Spielzeit" }, { "Xbox LIVE-", "Online-" }, { "Xbox LIVE", "Online" },
        { "Gamertag", "Spielername" },
    };
    constexpr Swap kFrench[] = {
        { "0.8125/Xbox LIVE", "0.8125/En ligne" },
        { "le Marché Xbox LIVE", "la boutique en ligne" }, { "Marché Xbox LIVE", "Boutique en ligne" }, { "abonnement Xbox LIVE Gold", "abonnement en ligne" },
        { "Groupe d’amis Xbox LIVE", "Groupe d’amis" }, { "Groupe d'amis Xbox LIVE", "Groupe d'amis" },
        { "la Console Xbox 360", "le PC" }, { "la console Xbox 360", "le PC" }, { "votre console Xbox 360", "votre PC" }, { "Xbox 360", "PC" },
        { "depuis l'Interface Xbox", "depuis le dossier de sauvegarde" }, { "dans l'interface Xbox", "dans les paramètres" }, { "l'Interface Xbox", "le dossier de sauvegarde" },
        { "fonctionnalités Xbox Live", "fonctionnalités en ligne" }, { "Connexion au Xbox LIVE", "Connexion en ligne" },
        { "déconnecté de Xbox LIVE", "déconnecté" }, { "accéder à Xbox LIVE", "accéder au jeu en ligne" }, { "à Xbox LIVE", "en ligne" },
        { "en ligne via Xbox LIVE", "en ligne" }, { "sur Xbox LIVE", "en ligne" }, { "via Xbox LIVE", "en ligne" }, { "Xbox LIVE", "en ligne" }, { "Gamertag", "Nom de joueur" },
    };
    constexpr Swap kSpanish[] = {
        { "0.8125/Xbox LIVE", "0.8125/En línea" },
        { "del Bazar de Xbox LIVE", "de la tienda en línea" }, { "del Bazar Xbox LIVE", "de la tienda en línea" }, { "el Bazar Xbox LIVE", "la tienda en línea" },
        { "Bazar Xbox LIVE", "Tienda en línea" }, { "de Xbox LIVE Marketplace", "de la tienda en línea" },
        { "suscripción a Xbox Live Gold", "suscripción en línea" }, { "Xbox LIVE Party", "grupo" },
        { "la consola Xbox 360", "el PC" }, { "tu consola Xbox 360", "tu PC" }, { "No apagues la consola", "No apagues el PC" }, { "Xbox 360", "PC" },
        { "desde la Interfaz Xbox", "desde la carpeta de guardado" }, { "en la interfaz Xbox", "en la carpeta de guardado" }, { "en la Guía Xbox", "en los ajustes" },
        { "Desconectado de Xbox LIVE", "Desconectado" }, { "las partidas de Xbox LIVE", "las partidas en línea" }, { "acceder a Xbox LIVE", "acceder al juego en línea" },
        { "en Xbox LIVE", "en línea" }, { "mediante Xbox LIVE", "en línea" }, { "con Xbox LIVE", "en línea" }, { "a Xbox LIVE", "en línea" }, { "de Xbox LIVE", "en línea" },
        { "Xbox LIVE", "en línea" }, { "Gamertag", "Nombre de jugador" },
    };
    constexpr Swap kItalian[] = {
        { "0.8125/Xbox LIVE", "0.8125/Online" },
        { "dal Marketplace Xbox LIVE", "dal negozio online" }, { "Marketplace Xbox LIVE", "Negozio online" }, { "file musicali da Xbox LIVE", "file musicali dal negozio online" },
        { "Abbonamento Xbox LIVE Gold", "abbonamento online" }, { "abbonamento Xbox LIVE Gold", "abbonamento online" }, { "Party Xbox LIVE", "Party" },
        { "la console Xbox 360", "il PC" }, { "XB360", "PC" }, { "Xbox 360", "PC" },
        { "dall'Xbox Dashboard", "dalla cartella dei salvataggi" }, { "da Xbox Dashboard", "dalla cartella dei salvataggi" }, { "tramite Xbox Dashboard", "nelle impostazioni" },
        { "tramite guida Xbox", "nelle impostazioni" }, { "Connessione a Xbox LIVE", "Connessione" },
        { "disconnesso da Xbox LIVE", "disconnesso" }, { "accedere a Xbox LIVE", "accedere online" }, { "menu di Xbox LIVE", "menu online" }, { "funzionalità di gioco di Xbox LIVE", "funzionalità online" },
        { "su Xbox LIVE", "online" }, { "in Xbox LIVE", "online" }, { "a Xbox LIVE", "online" }, { "di Xbox LIVE", "online" }, { "Xbox LIVE", "online" }, { "Gamertag", "Nome giocatore" },
    };

    struct Language { const Swap* list; size_t count; const char* guide; const char* menu; const char* menuCapitals; const char* noOnline; };
    // "You must be signed in to play this mode", by the console's language numbers (IV, V).
    constexpr const char* kSignIn[7][2] = {
        { "You must be signed in to Xbox LIVE to play this mode.", "You must be signed in to Xbox LIVE to play this mode." },
        { "You must be signed in to Xbox LIVE to play this mode.", "You must be signed in to Xbox LIVE to play this mode." },
        { "このモードに入る為にはXbox LIVEにサインインする必要があります。", "このモードで遊ぶためには\nXbox LIVEにサインインする必要があります。\nXbox ガイド ボタンを押してサインインしてください。" },
        { "Du musst für diesen Modus bei Xbox LIVE angemeldet sein.", "Du musst bei Xbox LIVE angemeldet sein, um in diesem Modus spielen zu können." },
        { "Vous devez être connecté à Xbox LIVE pour utiliser ce mode.", "Vous devez être connecté à Xbox LIVE pour accéder à ce mode de jeu." },
        { "Para jugar en este modo debes iniciar una sesión en Xbox LIVE.", "Debes iniciar sesión en Xbox LIVE para jugar en este modo." },
        { "Per giocare in questa modalità devi essere connesso a Xbox LIVE.", "Devi accedere a Xbox LIVE per giocare in questa modalità." },
    };
    template <size_t N> constexpr Language Lang(const Swap (&l)[N], const char* guide, const char* menu, const char* capitals, const char* noOnline) { return { l, N, guide, menu, capitals, noOnline }; }
    const Language& Now()
    {
        // By the console's numbers; any other language is English on both discs.
        static const Language k[7] = {
            Lang(kEnglish, "Xbox Guide button", "Online", "ONLINE", "Online play isn't available in this PC version."),
            Lang(kEnglish, "Xbox Guide button", "Online", "ONLINE", "Online play isn't available in this PC version."),
            Lang(kJapanese, "Xbox ガイド ボタン", "オンライン", "オンライン", "このPC版ではオンラインで遊ぶことはできません。"),
            Lang(kGerman, "Xbox Guide-Taste", "Online", "ONLINE", "Der Online-Modus ist in dieser PC-Version nicht verfügbar."),
            Lang(kFrench, "Xbox Guide", "En ligne", "EN LIGNE", "Le jeu en ligne n'est pas disponible dans cette version PC."),
            Lang(kSpanish, "Guía Xbox", "En línea", "EN LÍNEA", "El juego en línea no está disponible en esta versión de PC."),
            Lang(kItalian, "Guida Xbox", "Online", "ONLINE", "Il gioco online non è disponibile in questa versione PC."),
        };
        const int n = scc::options::Language();
        return k[n >= 1 && n <= 6 ? n : 0];
    }

    std::string Reworded(const std::string& line)
    {
        const Language& l = Now();
        std::string out = line;
        // "Sign in with the Guide button": there is nothing to sign in to.
        const size_t code = line.rfind("$P1/", 0) == 0 ? 4 : 0;
        const int number = scc::options::Language();
        const auto& signIn = kSignIn[number >= 1 && number <= 6 ? number : 0];
        if ((std::strstr(line.c_str(), l.guide) && line.find("Xbox LIVE") != std::string::npos) ||
            line.compare(code, std::string::npos, signIn[0]) == 0 || line.compare(code, std::string::npos, signIn[1]) == 0)
        {
            return line.substr(0, code) + l.noOnline;
        }
        if (line == "Xbox LIVE" || line == "$mXbox LIVE")   // the main menus
            return line.substr(0, line.size() - 9) + (GAME_SC4 ? l.menuCapitals : l.menu);
        for (size_t i = 0; i < l.count; i++)
        {
            const size_t n = std::strlen(l.list[i].from);
            for (size_t p = 0; (p = out.find(l.list[i].from, p)) != std::string::npos; p += std::strlen(l.list[i].to))
                out.replace(p, n, l.list[i].to);
        }
        return out;
    }

    // The line to show for the one the game found. Lines are kept: a menu holds on to them.
    uint32_t Line(uint8_t* base, uint32_t guest)
    {
        static const bool s_off = std::getenv("SCC_NO_TEXT_PATCH") != nullptr;
        if (s_off || guest < 0x10000)
            return guest;
        const char* text = reinterpret_cast<const char*>(base + guest);
        const size_t size = strnlen(text, 4096);
        if (size < 4 || size == 4096)
            return guest;
        uint64_t hash = 0xcbf29ce484222325ull;
        for (size_t i = 0; i < size; i++)
            hash = (hash ^ uint8_t(text[i])) * 0x100000001b3ull;
        static std::mutex s_lock;
        static std::unordered_map<uint64_t, uint32_t> s_lines;   // 0: as it is
        std::lock_guard lock(s_lock);
        if (const auto it = s_lines.find(hash); it != s_lines.end())
            return it->second ? it->second : guest;
        const std::string line(text, size), now = Reworded(line);
        static FILE* s_list = std::getenv("SCC_TEXT_LIST") ? std::fopen(std::getenv("SCC_TEXT_LIST"), "w") : nullptr;
        if (s_list)
            std::fprintf(s_list, "%s\n%s%s", line.c_str(), now != line ? "  -> " : "", now != line ? (now + "\n").c_str() : ""), std::fflush(s_list);
        uint32_t put = 0;
        if (now != line && (put = scc::g_mem.system.Alloc(uint32_t(now.size()) + 1, 16)))
        {
            std::memcpy(base + put, now.c_str(), now.size() + 1);
            static int s_logged = 0;
            if (s_logged++ < 3)
                scc::Log("Text: a line without the console's names (\"%.60s\")", now.c_str());
        }
        s_lines[hash] = put;
        return put ? put : guest;
    }
}

#if GAME_SC4
extern "C" void __imp__sub_822C7130(PPCContext& ctx, uint8_t* base);
PPC_FUNC(sub_822C7130)
{
    __imp__sub_822C7130(ctx, base);
    ctx.r3.u64 = Line(base, ctx.r3.u32);
}
#else
extern "C" void __imp__sub_82337478(PPCContext& ctx, uint8_t* base);
PPC_FUNC(sub_82337478)
{
    __imp__sub_82337478(ctx, base);
    ctx.r3.u64 = Line(base, ctx.r3.u32);
}
#endif
#endif
