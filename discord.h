// Widget Discord del dock: le ultime menzioni e i messaggi diretti, presi dalle notifiche che Discord manda gia' a
// Windows (notifiche.h). Nessun accesso a Discord, nessun token, nessuna rete: quello che Discord non notifica qui non
// compare, e la notifica non dice se era una menzione, un messaggio diretto o un canale con tutte le notifiche accese.
// I testi restano solo in memoria: non vanno ne' sul disco, ne' nel registro di Windows, ne' nel registro di --log.
#pragma once
#include <windows.h>
#include <roapi.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cwctype>
#include <set>
#include <string>
#include <utility>
#include <vector>
#include "notifiche.h"

namespace discord {

inline constexpr size_t MAX_VOCI = 20;   // quante se ne tengono (le piu' recenti)

struct Voce {
    UINT32 id = 0;
    std::wstring aumid, app;
    std::wstring autore, canale, testo;   // canale: "#generale, Canali testuali", vuoto se la notifica non lo dice
    INT64 quando = 0;                     // FILETIME (UTC)
    uint64_t seq = 0;                     // ordine di arrivo; 0 = c'era gia' quando il widget si e' acceso
};

struct Riepilogo {
    bool letto = false;       // arrivata almeno una risposta da Windows
    bool permesso = false;    // accesso alle notifiche consentito
    int nonLette = 0;         // arrivate dopo l'ultima apertura del pannello (anche oltre MAX_VOCI)
    uint64_t evidenza = 0;    // le voci con seq maggiore erano nuove all'ultima apertura
    std::vector<Voce> voci;   // dalla piu' recente
};

inline std::wstring minuscolo(std::wstring s) {
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

// la notifica e' di Discord (anche PTB e Canary)? AUMID dell'installazione normale ("com.squirrel.Discord.Discord") o,
// se e' un altro, il nome dell'app
inline bool eDiscord(const std::wstring& aumid, const std::wstring& app) {
    if (minuscolo(aumid).rfind(L"com.squirrel.discord", 0) == 0) return true;
    const std::wstring n = minuscolo(app);
    return n == L"discord" || n == L"discord ptb" || n == L"discord canary";
}

// "Anna (#generale, Canali testuali)" -> "Anna" e "#generale, Canali testuali". Un titolo di un'altra forma (messaggio
// diretto, gruppo, chiamata) resta com'e'
inline void separaCanale(const std::wstring& titolo, std::wstring& autore, std::wstring& canale) {
    autore = titolo; canale.clear();
    const size_t p = titolo.find(L" (#");
    if (p == std::wstring::npos || p == 0 || titolo.back() != L')') return;
    autore = titolo.substr(0, p);
    canale = titolo.substr(p + 2, titolo.size() - p - 3);
}

// L'elenco in memoria. Senza thread ne' finestre: la sincronizzazione la fa Monitor
class Elenco {
public:
    explicit Elenco(INT64 inizio = 0) : inizio(inizio) {}

    // Aggiunge le notifiche di Discord mai viste. Quelle che spariscono da Windows restano: e' l'elenco delle recenti.
    // true se e' cambiato qualcosa. La lista puo' essere parziale o piu' vecchia di una gia' passata: non toglie niente
    bool integra(const std::vector<notifiche::Notifica>& lista) {
        bool cambiato = !r.letto || !r.permesso;
        r.letto = r.permesso = true;
        for (auto it = lista.rbegin(); it != lista.rend(); ++it) {   // (lista dalla piu' recente: si parte dalla piu' vecchia)
            const notifiche::Notifica& n = *it;
            if (!eDiscord(n.aumid, n.app) || !viste.insert({n.quando, n.id}).second) continue;
            Voce v;
            v.id = n.id; v.aumid = n.aumid; v.app = n.app; v.testo = n.testo; v.quando = n.quando;
            separaCanale(n.titolo.empty() ? n.app : n.titolo, v.autore, v.canale);
            // quelle gia' presenti all'accensione del widget si mostrano ma non si contano
            if (n.quando >= inizio) v.seq = ++ultima;
            const auto dove = std::find_if(r.voci.begin(), r.voci.end(), [&](const Voce& x) { return x.quando <= v.quando; });
            r.voci.insert(dove, std::move(v));
            cambiato = true;
        }
        if (r.voci.size() > MAX_VOCI) r.voci.resize(MAX_VOCI);
        while (viste.size() > 4096) viste.erase(viste.begin());   // (le piu' vecchie: Windows ne tiene molte meno)
        conta();
        return cambiato;
    }

    // lettura non riuscita: se non ce n'e' mai stata una buona, il permesso manca
    bool nonLeggibile() {
        if (r.letto) return false;   // (un errore di un momento non cancella l'elenco)
        r.letto = true;
        return true;
    }

    // pannello aperto adesso: niente piu' da leggere, e le nuove di adesso restano segnate finche' non si riapre
    void apri() { r.evidenza = lette; segnaLette(); }
    // arrivate a pannello gia' aperto: lette, ma segnate con le altre
    void segnaLette() { lette = ultima; conta(); }
    void svuota() { r.voci.clear(); segnaLette(); }

    const Riepilogo& riepilogo() const { return r; }

private:
    Riepilogo r;
    INT64 inizio = 0;
    std::set<std::pair<INT64, UINT32>> viste;   // (data, ID di Windows), dalla piu' vecchia
    uint64_t ultima = 0, lette = 0;
    void conta() { r.nonLette = (int)std::min<uint64_t>(ultima - lette, 9999); }
};

// Tiene aggiornato l'elenco. Con le notifiche di FluidWin accese le letture le fa gia' il banner e arrivano da
// alimenta; altrimenti legge un thread suo (GetNotificationsAsync aspetta Windows, vedi banner.h)
class Monitor {
public:
    std::atomic<uint64_t> versione{0};

    ~Monitor() { ferma(); }

    void avvia(HWND h, UINT m) {
        if (threadH && !(fermato && ferma(0))) return;
        AcquireSRWLockExclusive(&lock);
        if (!acceso) { elenco = Elenco(adessoFt()); acceso = true; }   // (il dock che riparte non perde l'elenco)
        ReleaseSRWLockExclusive(&lock);
        finestra = h; messaggio = m; fermato = false;
        stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!stop) return;
        threadH = CreateThread(nullptr, 0, lavoro, this, 0, nullptr);
        if (!threadH) { CloseHandle(stop); stop = nullptr; }
        else SetThreadPriority(threadH, THREAD_PRIORITY_BELOW_NORMAL);
    }

    bool ferma(DWORD ms = 2000) {
        if (!threadH) return true;
        fermato = true;
        SetEvent(stop);
        if (WaitForSingleObject(threadH, ms) != WAIT_OBJECT_0) return false;
        CloseHandle(threadH); threadH = nullptr;
        CloseHandle(stop); stop = nullptr;
        return true;
    }

    // widget spento: i testi non restano in memoria
    void dimentica() {
        AcquireSRWLockExclusive(&lock);
        elenco = Elenco(); acceso = false;
        ReleaseSRWLockExclusive(&lock);
        versione++;
    }

    // le letture le fa il banner (true) o questo thread (false)
    void leggeIlBanner(bool si) { esterna = si; }
    void alimenta(const std::vector<notifiche::Notifica>& lista) { cambia([&](Elenco& e) { return e.integra(lista); }); }

    void apri() { cambia([](Elenco& e) { e.apri(); return true; }); }
    void segnaLette() { cambia([](Elenco& e) { if (!e.riepilogo().nonLette) return false; e.segnaLette(); return true; }); }
    void svuota() { cambia([](Elenco& e) { e.svuota(); return true; }); }

    Riepilogo copia() {
        AcquireSRWLockShared(&lock);
        Riepilogo r = elenco.riepilogo();
        ReleaseSRWLockShared(&lock);
        return r;
    }

private:
    SRWLOCK lock = SRWLOCK_INIT;
    Elenco elenco;                 // sotto lock
    bool acceso = false;           // sotto lock: fra avvia e dimentica
    std::atomic<bool> esterna{false};
    bool fermato = false;          // (thread principale) chiesto lo stop
    HANDLE stop = nullptr, threadH = nullptr;
    HWND finestra = nullptr;
    UINT messaggio = 0;

    static INT64 adessoFt() {
        FILETIME f; GetSystemTimeAsFileTime(&f);
        return ((INT64)f.dwHighDateTime << 32) | f.dwLowDateTime;
    }

    template <class F> void cambia(F f) {
        AcquireSRWLockExclusive(&lock);
        const bool si = acceso && f(elenco);
        ReleaseSRWLockExclusive(&lock);
        if (!si) return;
        versione++;
        if (finestra) PostMessageW(finestra, messaggio, 0, 0);
    }

    static DWORD WINAPI lavoro(LPVOID p) {
        Monitor* me = (Monitor*)p;
        RoInitialize(RO_INIT_MULTITHREADED);
        {
            notifiche::Lettore l;   // suo: gli oggetti di Windows restano su questo thread
            bool riuscita = false;
            ULONGLONG ultimaLettura = 0;
            do {
                // la prima lettura riuscita si fa sempre: il banner avvisa solo quando l'elenco cambia. Poi ogni 3 s, 6
                // senza nessuno al PC da 2 minuti (ogni lettura costa a Windows ~15 ms di CPU, vedi banner.h)
                if (riuscita && me->esterna) continue;
                LASTINPUTINFO li{sizeof li, 0};
                const bool assente = GetLastInputInfo(&li) && GetTickCount() - li.dwTime >= 120000;
                if (assente && ultimaLettura && GetTickCount64() - ultimaLettura < 6000) continue;
                ultimaLettura = GetTickCount64();
                std::vector<notifiche::Notifica> lista;
                if (l.leggi(lista)) { riuscita = true; me->alimenta(lista); }
                else me->cambia([](Elenco& e) { return e.nonLeggibile(); });
            } while (WaitForSingleObject(me->stop, 3000) == WAIT_TIMEOUT);
            l.chiudi();   // prima di RoUninitialize
        }
        RoUninitialize();
        return 0;
    }
};

}  // namespace discord
