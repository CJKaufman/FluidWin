// Clic e tasti mandati a Windows (SendInput), tutti da un thread che fa solo questo. SendInput non e' una scrittura e
// via: Windows chiama i ganci di tutti i programmi, compreso il nostro, e torna quando hanno risposto; due invii alla
// volta si aspettano. Prima lo chiamavano il gancio del mouse (anche da dentro il gancio, mentre Windows gli stava
// consegnando un altro nostro invio), quello della tastiera e il thread principale. Su un PC (1.6.2-e, 12 dicembre 2026)
// il thread del gancio e' rimasto fermo per sempre dentro SendInput: niente piu' ingrandimenti animati, il mouse a stento
// per un momento, gli invii degli altri programmi fermi anche loro e FluidWin impossibile da chiudere. Perche' Windows
// non l'abbia fatto tornare non e' dimostrato; qui non c'e' piu' nessun invio annidato e nessun gancio che ne aspetta uno.
// Un invio che non torna entro LIMITE_MS: bloccato() e' vero finche' non torna, quello che era in coda si butta (clic
// arrivati secondi dopo sarebbero peggio di clic persi) e chi trattiene clic o movimenti deve smettere subito.
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <atomic>
#include <deque>
#include <vector>

namespace invio {

static constexpr ULONGLONG LIMITE_MS = 350;
typedef void (*Finito)(UINT chiesti, UINT messi);   // (sul thread degli invii; messi 0 = buttato)
struct Blocco { std::vector<INPUT> in; Finito finito; HANDLE fatto; DWORD attesa; };   // (attesa: ms prima di mandarlo)

struct Stato {
    SRWLOCK lucchetto = SRWLOCK_INIT;
    std::deque<Blocco> coda;
    HANDLE sveglia = nullptr;
    int provaFermo = 0;             // (--prova-invii N, solo con --log) l'invio numero N non torna mai, come nel guasto
    DWORD provaFermoMs = INFINITE;   // (--prova-invii-ms M) oppure torna dopo M ms
    std::atomic<ULONGLONG> da{0};   // da quando dura l'invio in corso (0: nessuno)
};
inline Stato& io() { static Stato* s = new Stato; return *s; }   // (mai distrutto: il thread puo' essere fermo in SendInput)

inline bool bloccato() {
    const ULONGLONG d = io().da.load();
    return d && GetTickCount64() - d > LIMITE_MS;
}

inline DWORD WINAPI thread(LPVOID) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);   // (come i ganci: chi preme aspetta questo)
    Stato& s = io();
    for (;;) {
        WaitForSingleObject(s.sveglia, INFINITE);
        for (;;) {
            Blocco b{};
            AcquireSRWLockExclusive(&s.lucchetto);
            const bool vuota = s.coda.empty();
            if (!vuota) { b = std::move(s.coda.front()); s.coda.pop_front(); s.da = GetTickCount64(); }
            ReleaseSRWLockExclusive(&s.lucchetto);
            if (vuota) break;
            if (s.provaFermo > 0) { s.provaFermo--; if (!s.provaFermo) Sleep(s.provaFermoMs); }
            if (b.attesa) { Sleep(b.attesa); s.da = GetTickCount64(); }   // (l'attesa voluta non conta nel limite)
            const UINT messi = SendInput((UINT)b.in.size(), b.in.data(), sizeof(INPUT));
            std::deque<Blocco> vecchi;
            AcquireSRWLockExclusive(&s.lucchetto);
            if (bloccato()) vecchi.swap(s.coda);   // tornato tardi: quelli rimasti dietro non valgono piu'
            s.da = 0;
            ReleaseSRWLockExclusive(&s.lucchetto);
            if (b.finito) b.finito((UINT)b.in.size(), messi);
            if (b.fatto) { SetEvent(b.fatto); CloseHandle(b.fatto); }
            for (Blocco& v : vecchi) { if (v.finito) v.finito((UINT)v.in.size(), 0); if (v.fatto) { SetEvent(v.fatto); CloseHandle(v.fatto); } }
        }
    }
    return 0;
}

// Prima dei ganci: il thread resta per tutta la vita di FluidWin
inline bool avvia() {
    Stato& s = io();
    if (s.sveglia) return true;
    s.sveglia = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    const HANDLE t = s.sveglia ? CreateThread(nullptr, 0, thread, nullptr, 0, nullptr) : nullptr;
    if (!t) { if (s.sveglia) CloseHandle(s.sveglia); s.sveglia = nullptr; return false; }
    CloseHandle(t);
    return true;
}

// In coda, nell'ordine in cui si chiama, e torna subito. false: non partira' (thread non avviato o invii bloccati)
inline bool manda(const INPUT* in, int n, Finito finito = nullptr, HANDLE fatto = nullptr, DWORD attesa = 0) {
    Stato& s = io();
    if (n <= 0 || !s.sveglia || bloccato()) return false;
    AcquireSRWLockExclusive(&s.lucchetto);
    s.coda.push_back(Blocco{std::vector<INPUT>(in, in + n), finito, fatto, attesa});
    ReleaseSRWLockExclusive(&s.lucchetto);
    SetEvent(s.sveglia);
    return true;
}

// Come manda, ma aspetta che sia passato (per chi subito dopo ne ha bisogno), al massimo LIMITE_MS. Non dai ganci
inline bool mandaEAspetta(const INPUT* in, int n) {
    HANDLE e = CreateEventW(nullptr, TRUE, FALSE, nullptr), suo = nullptr;
    if (!e || !DuplicateHandle(GetCurrentProcess(), e, GetCurrentProcess(), &suo, 0, FALSE, DUPLICATE_SAME_ACCESS)) { if (e) CloseHandle(e); return manda(in, n); }
    bool ok = manda(in, n, nullptr, suo);   // (suo lo chiude il thread)
    if (!ok) CloseHandle(suo);
    else ok = WaitForSingleObject(e, (DWORD)LIMITE_MS) == WAIT_OBJECT_0;
    CloseHandle(e);
    return ok;
}

// All'uscita: aspetta che la coda sia vuota, al massimo ms
inline void svuota(DWORD ms) {
    Stato& s = io();
    for (const ULONGLONG fine = GetTickCount64() + ms; GetTickCount64() < fine; Sleep(5)) {
        AcquireSRWLockExclusive(&s.lucchetto);
        const bool finita = s.coda.empty() && !s.da.load();
        ReleaseSRWLockExclusive(&s.lucchetto);
        if (finita) return;
    }
}

}  // namespace invio
