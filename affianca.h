// Affiancamento di FluidWin al posto dello Snap di Windows: trascinando una finestra sul bordo in alto si ingrandisce,
// sul bordo a sinistra o a destra prende meta' schermo, negli angoli un quarto; Win+Sinistra/Destra fanno lo stesso
// da tastiera. Cosi' ogni ingrandimento o affiancamento chiesto dall'utente passa da FluidWin PRIMA di succedere, e
// l'animazione e' sempre preparata (copertura con la foto, poi il comando: vedi preparaZoom in fluidwin.cpp).
// Lo Snap di Windows si spegne solo mentre FluidWin e' aperto e solo per la sessione: SPI_SETWINARRANGING senza
// SPIF_UPDATEINIFILE (l'impostazione salvata non cambia; dopo un riavvio del PC torna da sola). Prima di spegnerlo si
// scrive il segno SnapDaRimettere in HKCU\Software\FluidWin: lo rimettono l'uscita, il guardiano e l'avvio dopo un
// crash (ripristinaSeServe in ripristinaTutte). Le finestre delle app avviate come amministratore FluidWin non le puo'
// spostare (Windows non lo permette a un programma normale): con lo Snap spento non si affiancano (scelta dell'utente).
// Staccata da una casella, la finestra resta con la forma della casella (niente "misura di prima": scelta dell'utente).
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <windowsx.h>
#include <cmath>
#include <algorithm>
#include <functional>
#include <vector>
#include "vetro.h"

namespace affianca {

inline std::function<void(const char*)>& registro() { static std::function<void(const char*)> r; return r; }
inline void scrivi(const char* s) { if (registro()) registro()(s); }

// ---- Snap di Windows ----
inline const wchar_t* CHIAVE = L"Software\\FluidWin";
inline bool& spentoDaNoi() { static bool b = false; return b; }

// lettura che distingue "non si sa" da "spento" (R20261116-011042-S1): false se la lettura non riesce
inline bool leggiSnap(bool& acceso) { BOOL b = TRUE; if (!SystemParametersInfoW(SPI_GETWINARRANGING, 0, &b, 0)) return false; acceso = b != FALSE; return true; }

// spegne lo Snap di Windows (solo per la sessione) ricordandosi di rimetterlo. true: lo Snap e' spento (anche se lo
// era gia'), quindi l'affiancamento di FluidWin puo' prendere il suo posto; false: resta acceso, FluidWin no
// (R20261121-001054-S15). Stato iniziale non leggibile: non si tocca niente. Prima "non si sa" contava come acceso, e
// uno Snap spento dall'utente veniva poi riacceso all'uscita (R20261121-003154-S1)
inline bool spegniSnap() {
    // (niente scorciatoia su spentoDaNoi: un rimettiSnap riuscito ma non riletto lo lascia vero con lo Snap acceso, e
    // FluidWin affiancava insieme a Windows; si rilegge sempre, R20261121-115445 conferma di S15)
    bool prima = true;
    if (!leggiSnap(prima)) { scrivi("affianca: stato dello Snap di Windows non leggibile, resta com'e'"); return false; }
    if (!prima) return true;
    const DWORD uno = 1;
    // prima il segno: se FluidWin cade subito dopo, il guardiano sa cosa rimettere
    if (RegSetKeyValueW(HKEY_CURRENT_USER, CHIAVE, L"SnapDaRimettere", REG_DWORD, &uno, sizeof(uno)) != ERROR_SUCCESS) { scrivi("affianca: segno non scritto, lo Snap di Windows resta acceso"); return false; }
    // (il valore va in pvParam, come dice la documentazione di SPI_SETWINARRANGING; si mette anche in uiParam, che
    // misurato Windows legge pure: R20261116-010212-S1)
    bool acceso = true;
    const bool fatto = SystemParametersInfoW(SPI_SETWINARRANGING, FALSE, (PVOID)(UINT_PTR)FALSE, SPIF_SENDCHANGE) != FALSE;
    const bool letto = fatto && leggiSnap(acceso);
    // spento, o spento senza poterlo rileggere: si tiene il segno (meglio rimettere una volta di troppo che mai)
    if (fatto && (!letto || !acceso)) { spentoDaNoi() = true; scrivi(letto ? "affianca: Snap di Windows spento (solo per la sessione)" : "affianca: Snap di Windows spento (stato non riletto, segno tenuto)"); return true; }
    RegDeleteKeyValueW(HKEY_CURRENT_USER, CHIAVE, L"SnapDaRimettere"); scrivi("affianca: Snap di Windows non spento");
    return false;
}
// lo rimette se l'aveva spento FluidWin (anche un FluidWin di prima caduto: c'e' il segno)
inline void rimettiSnap() {
    DWORD v = 0, n = sizeof(v);
    const bool segno = RegGetValueW(HKEY_CURRENT_USER, CHIAVE, L"SnapDaRimettere", RRF_RT_REG_DWORD, nullptr, &v, &n) == ERROR_SUCCESS && v;
    if (!segno && !spentoDaNoi()) return;
    // il segno si toglie solo se lo Snap risulta davvero acceso dopo (riletto)
    bool acceso = false;
    if (SystemParametersInfoW(SPI_SETWINARRANGING, TRUE, (PVOID)(UINT_PTR)TRUE, SPIF_SENDCHANGE) && leggiSnap(acceso) && acceso) {
        RegDeleteKeyValueW(HKEY_CURRENT_USER, CHIAVE, L"SnapDaRimettere");
        spentoDaNoi() = false;
        scrivi("affianca: Snap di Windows rimesso");
    } else scrivi("affianca: Snap di Windows non rimesso (riprova al prossimo giro)");
}

// ---- caselle ----
enum Zona { NESSUNA = 0, PIENO, SINISTRA, DESTRA, ALTO_SX, ALTO_DX, BASSO_SX, BASSO_DX, CENTRO };

// rettangolo visibile della casella z sullo schermo m (area di lavoro)
inline RECT rettZona(HMONITOR m, Zona z) {
    MONITORINFO mi{}; mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(m, &mi)) return {};
    const RECT a = mi.rcWork;
    const LONG cx = (a.left + a.right) / 2, cy = (a.top + a.bottom) / 2;
    switch (z) {
        case PIENO:    return a;
        case SINISTRA: return {a.left, a.top, cx, a.bottom};
        case DESTRA:   return {cx, a.top, a.right, a.bottom};
        case ALTO_SX:  return {a.left, a.top, cx, cy};
        case ALTO_DX:  return {cx, a.top, a.right, cy};
        case BASSO_SX: return {a.left, cy, cx, a.bottom};
        case BASSO_DX: return {cx, cy, a.right, a.bottom};
        case CENTRO: {   // finestra "staccata" da tastiera: al centro, 60% x 75%
            const LONG w = (a.right - a.left) * 6 / 10, h = (a.bottom - a.top) * 3 / 4;
            return {cx - w / 2, cy - h / 2, cx - w / 2 + w, cy - h / 2 + h};
        }
        default: return {};
    }
}

// in quale casella sta adesso una finestra (rettangolo visibile, tolleranza di qualche pixel); NESSUNA se in nessuna
inline Zona zonaDi(const RECT& v, HMONITOR m) {
    for (Zona z : {SINISTRA, DESTRA, ALTO_SX, ALTO_DX, BASSO_SX, BASSO_DX}) {
        const RECT r = rettZona(m, z);
        if (std::abs(r.left - v.left) <= 6 && std::abs(r.top - v.top) <= 6 && std::abs(r.right - v.right) <= 6 && std::abs(r.bottom - v.bottom) <= 6) return z;
    }
    return NESSUNA;
}

// un altro schermo subito oltre quel punto? (sui bordi in comune il mouse passa di la': niente casella)
inline bool oltre(POINT p) { return MonitorFromPoint(p, MONITOR_DEFAULTTONULL) != nullptr; }

// casella sotto il mouse mentre si trascina: bordo in alto -> pieno (negli angoli in alto: quarti), bordi laterali ->
// meta' (vicino agli angoli: quarti). Su un bordo laterale in comune con un altro schermo il mouse non si ferma: li' vale
// una fascia di 8 punti e 'comune' e' vero, e chi chiama accetta la casella solo se il mouse ci resta un attimo (prima
// quei bordi erano esclusi, e con due schermi affiancati meta' delle caselle non c'era: issue #79)
inline Zona zonaDalPunto(POINT p, HMONITOR& m, bool& comune) {
    comune = false;
    m = MonitorFromPoint(p, MONITOR_DEFAULTTONULL);
    MONITORINFO mi{}; mi.cbSize = sizeof(mi);
    if (!m || !GetMonitorInfoW(m, &mi)) return NESSUNA;
    const RECT s = mi.rcMonitor;
    const float d = vetro::dpiMonitor(m);
    const LONG angolo = (LONG)std::lround(72 * d), bordo = 2;
    const bool su = p.y <= s.top + bordo - 1 && !oltre({p.x, s.top - 1});
    const bool sx = p.x <= s.left + bordo - 1 && !oltre({s.left - 1, p.y});
    const bool dx = p.x >= s.right - bordo && !oltre({s.right, p.y});
    if (su) {
        if (p.x < s.left + angolo) return ALTO_SX;
        if (p.x >= s.right - angolo) return ALTO_DX;
        return PIENO;
    }
    const LONG fascia = (LONG)std::lround(8 * d);
    const bool sxC = !sx && p.x < s.left + fascia && oltre({s.left - 1, p.y}), dxC = !dx && p.x >= s.right - fascia && oltre({s.right, p.y});
    comune = sxC || dxC;
    if (sx || sxC) return p.y < s.top + angolo ? ALTO_SX : p.y >= s.bottom - angolo ? BASSO_SX : SINISTRA;
    if (dx || dxC) return p.y < s.top + angolo ? ALTO_DX : p.y >= s.bottom - angolo ? BASSO_DX : DESTRA;
    return NESSUNA;
}

// le caselle che restano libere dopo aver messo una finestra in z (per proporre le altre finestre, proposte.h)
inline std::vector<RECT> restoDi(Zona z, HMONITOR m) {
    std::vector<RECT> r;
    if (z == SINISTRA || z == DESTRA) r.push_back(rettZona(m, z == SINISTRA ? DESTRA : SINISTRA));
    else if (z >= ALTO_SX && z <= BASSO_DX) for (Zona q : {ALTO_SX, ALTO_DX, BASSO_SX, BASSO_DX}) if (q != z) r.push_back(rettZona(m, q));
    return r;
}

// ---- anteprima: vetro che mostra dove andra' la finestra (molla verso la casella, sfuma uscendo) ----
class Anteprima {
public:
    // mostra (o sposta) l'anteprima sulla casella r; 'da' e' il punto da cui cresce la prima volta
    void verso(const RECT& r, POINT da, HWND sotto) {
        if (!fin.fin && !crea()) return;
        if (!acceso) {   // nasce piccola attorno al mouse
            disegnata = false;
            x = da.x - 20; y = da.y - 20; w = 40; h = 40; vx = vy = vw = vh = 0; k = 0;
            fin.aggiornaTema();
        }
        obj = r; acceso = true; uscendo = false; sottoDi = sotto;
        avvia();
    }
    void togli() { if (acceso && !uscendo) { uscendo = true; avvia(); } }
    void subito() { acceso = false; uscendo = false; if (fin.fin) { ferma(); ShowWindow(fin.fin, SW_HIDE); } }
    // Battito acceso e spento da qui: ripartendo da fermo il tempo del fotogramma prima e' "adesso". Prima tPrec restava
    // all'ultima animazione (anche minuti prima) e il primo passo saltava sempre di 34 ms (revisione profonda G-05)
    void avvia() { if (!inMoto) { tPrec = vetro::secondi(); inMoto = true; } vetro::battito(fin.fin, 1); }
    void ferma() { scriviTempi(); inMoto = false; vetro::fermaBattito(fin.fin, 1); }
    bool inMoto = false;
    void (*registro)(const char*) = nullptr;   // (--log) a ogni animazione finita, quanto aspetta ogni chiamata

    // Un disegno a vuoto all'avvio (trasparente, poi nascosta): il primo disegno di Direct2D costava 46-50 ms, sul thread
    // principale, la prima volta che compariva la casella
    void prepara() {
        if (fin.fin || !crea()) return;
        const double t0 = vetro::secondi();
        const RECT a = vetro::areaPrimaria();
        fw = std::max(8L, (a.right - a.left) / 2); fh = std::max(8L, a.bottom - a.top);
        fin.alfa(0);
        fin.posizionaScalata(a.left, a.top, fw, fh, fw, fh, HWND_TOPMOST, SWP_SHOWWINDOW);
        disegna();
        ShowWindow(fin.fin, SW_HIDE);
        fin.sgonfia();   // (la superficie torna alla misura giusta quando serve)
        if (registro) { char b[80]; snprintf(b, sizeof(b), "anteprima: preparata in %.1f ms", (vetro::secondi() - t0) * 1000); registro(b); }
    }

    bool messaggio(HWND, UINT m, WPARAM w, LPARAM, LRESULT& r) {
        r = 0;
        if (m == WM_TIMER && w == 1) { passo(); return true; }
        if (m == WM_PAINT) { disegna(); return true; }
        return false;
    }

private:
    vetro::Finestra fin;
    bool acceso = false, uscendo = false;
    RECT obj{};
    double x = 0, y = 0, w = 0, h = 0, vx = 0, vy = 0, vw = 0, vh = 0, k = 0, tPrec = 0;
    struct Tempo { double somma = 0, max = 0; void conta(double s) { somma += s; max = std::max(max, s); } };
    Tempo tSposta, tDisegna, tAlfa; int passi = 0;
    bool disegnata = false;
    void scriviTempi() {
        if (registro && passi) {
            char b[300];
            snprintf(b, sizeof(b), "anteprima: %d passi, superficie %dx%d; sposta medio %.1f max %.1f ms, disegna medio %.1f max %.1f ms, opacita' medio %.1f max %.1f ms",
                     passi, fin.W, fin.H, tSposta.somma / passi * 1000, tSposta.max * 1000, tDisegna.somma / passi * 1000, tDisegna.max * 1000,
                     tAlfa.somma / passi * 1000, tAlfa.max * 1000);
            registro(b);
        }
        passi = 0; tSposta = tDisegna = tAlfa = {};
    }
    int fw = 1, fh = 1;   // misura della finestra adesso (la superficie ha quella finale)
    HWND sottoDi = nullptr;

    bool crea() {
        if (!fin.crea(L"FluidWin.Affianca", vetro::procedura<Anteprima>, this, false)) return false;
        // trasparente al mouse: il trascinamento continua sotto
        SetWindowLongPtrW(fin.fin, GWL_EXSTYLE, GetWindowLongPtrW(fin.fin, GWL_EXSTYLE) | WS_EX_TRANSPARENT);
        tPrec = vetro::secondi();
        return true;
    }
    static bool molla(double& v, double& vel, double obj, double dt) {
        const double kk = 520, c = 2 * std::sqrt(kk) * 0.86;
        vel += (-kk * (v - obj) - c * vel) * dt; v += vel * dt;
        if (std::fabs(v - obj) < 0.4 && std::fabs(vel) < 4) { v = obj; vel = 0; return false; }
        return true;
    }
    void passo() {
        if (!acceso) { ferma(); return; }   // (battito arrivato dopo la chiusura: vedi Riquadro::passo)
        const double t = vetro::secondi(), dt = std::clamp(t - tPrec, 0.001, 0.034); tPrec = t;
        bool ancora = false;
        if (uscendo) {   // sfuma
            k = std::max(0.0, k - dt / 0.16);
            if (k <= 0) { subito(); return; }
            ancora = true;
        } else {
            k = std::min(1.0, k + dt / 0.14); if (k < 1) ancora = true;
            ancora |= molla(x, vx, (double)obj.left, dt); ancora |= molla(y, vy, (double)obj.top, dt);
            ancora |= molla(w, vw, (double)(obj.right - obj.left), dt); ancora |= molla(h, vh, (double)(obj.bottom - obj.top), dt);
        }
        // margine interno di 8 punti (come i layout di Windows 11)
        const double m = 8 * fin.dpi;
        const double cx = x + w / 2, cy = y + h / 2, ww = std::max(8.0, w - 2 * m), hh = std::max(8.0, h - 2 * m);
        // sotto la finestra trascinata (e sotto la gelatina, che sta nell'overlay di FluidWin)
        // superficie della misura finale, fissa per tutta l'animazione: prima si rifaceva a ogni passo, sul thread
        // principale, mentre la gelatina si muoveva (PC con due schede: 60 messaggi lenti, in media 21 ms, fino a 59)
        const int W0 = fin.W, H0 = fin.H;
        fw = (int)std::lround(ww); fh = (int)std::lround(hh);
        const double t1 = vetro::secondi();
        fin.posizionaScalata((int)std::lround(cx - ww / 2), (int)std::lround(cy - hh / 2), fw, fh,
                      (int)std::lround(std::max(8.0, obj.right - obj.left - 2 * m)), (int)std::lround(std::max(8.0, obj.bottom - obj.top - 2 * m)),
                      sottoDi && IsWindow(sottoDi) ? sottoDi : HWND_TOPMOST, SWP_SHOWWINDOW);
        const double t2 = vetro::secondi();
        fin.alfa(k);
        const double t3 = vetro::secondi();
        // si disegna solo con la superficie nuova e da ferma: in movimento DWM stira quella che c'e' gia'. Il disegno era
        // la parte piu' cara del passo (sulla Vega 11 7 ms, un fotogramma intero a 144 Hz: gelatina a 95-122)
        if (!disegnata || fin.W != W0 || fin.H != H0 || (!ancora && !uscendo)) { disegna(); disegnata = true; }
        const double t4 = vetro::secondi();
        passi++; tSposta.conta(t2 - t1); tAlfa.conta(t3 - t2); tDisegna.conta(t4 - t3);
        if (!ancora) ferma();
    }
    void disegna() {
        if (!fin.inizia(0.6f)) return;
        // si disegna in pixel della finestra: la scala compensa lo stiramento della superficie (vedi passo), cosi' bordo
        // e angoli restano della misura giusta
        const float w = (float)std::max(1, fw), h = (float)std::max(1, fh);
        fin.rt->SetTransform(D2D1::Matrix3x2F::Scale(fin.W / w, fin.H / h));
        // un velo azzurro e un bordo chiaro sopra il vetro
        fin.pen->SetColor(fin.scuro ? D2D1::ColorF(0.35f, 0.6f, 1.0f, 0.16f) : D2D1::ColorF(0.1f, 0.45f, 1.0f, 0.12f));
        fin.rt->FillRectangle({0, 0, w, h}, fin.pen);
        fin.pen->SetColor(fin.scuro ? D2D1::ColorF(1, 1, 1, 0.35f) : D2D1::ColorF(1, 1, 1, 0.7f));
        const float r = fin.raggio();
        fin.rt->DrawRoundedRectangle({{1, 1, w - 1, h - 1}, r, r}, fin.pen, 1.5f * fin.dpi);
        fin.finisci();
    }
};

// ---- riquadro dei layout (al posto di quello di Windows 11 sul tasto ingrandisci, e Win+Z) ----
// Disposizioni in millesimi dell'area di lavoro: meta' e meta', due terzi e un terzo, tre colonne, quattro quarti
struct Disposizione { int n; RECT p[4]; };
inline const Disposizione* disposizioni(int& quante) {
    static const Disposizione d[] = {
        {2, {{0, 0, 500, 1000}, {500, 0, 1000, 1000}}},
        {2, {{0, 0, 667, 1000}, {667, 0, 1000, 1000}}},
        {3, {{0, 0, 333, 1000}, {333, 0, 667, 1000}, {667, 0, 1000, 1000}}},
        {4, {{0, 0, 500, 500}, {500, 0, 1000, 500}, {0, 500, 500, 1000}, {500, 500, 1000, 1000}}},
    };
    quante = (int)(sizeof(d) / sizeof(d[0]));
    return d;
}
// rettangolo visibile di una casella (millesimi) sull'area di lavoro dello schermo m
inline RECT rettMillesimi(HMONITOR m, const RECT& p) {
    MONITORINFO mi{}; mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(m, &mi)) return {};
    const RECT a = mi.rcWork; const LONG w = a.right - a.left, h = a.bottom - a.top;
    return {a.left + w * p.left / 1000, a.top + h * p.top / 1000, a.left + w * p.right / 1000, a.top + h * p.bottom / 1000};
}

// Il riquadro: vetro con le disposizioni in miniatura; la casella sotto il mouse si accende, il clic la sceglie.
// Si chiude scegliendo, con il mouse fuori dal riquadro e dal tasto per un attimo, con un clic altrove o con Esc
class Riquadro {
public:
    // finestra, casella (rettangolo visibile), schermo, altre caselle della stessa disposizione
    std::function<void(HWND, const RECT&, HMONITOR, const std::vector<RECT>&)> scelto;

    // per la finestra h, appeso sotto il punto 'ancora' (centro in basso del tasto); 'tasto': zona in cui il mouse
    // puo' restare senza che si chiuda (il tasto ingrandisci). daTastiera: Win+Z (si chiude solo con Esc o un clic)
    void mostra(HWND h, POINT ancora, const RECT& tasto, bool daTastiera) {
        if (!fin.fin && !crea()) return;
        finestra = h; zonaTasto = tasto; tastiera = daTastiera; trascina = false;
        mon = MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST);
        fin.aggiornaTema();
        fin.dpi = vetro::dpiMonitor(MonitorFromPoint(ancora, MONITOR_DEFAULTTONEAREST));
        const float d = fin.dpi;
        int quante = 0; disposizioni(quante);
        w = (int)std::lround((2 * MARGINE + quante * CARTA_L + (quante - 1) * SPAZIO) * d);
        hh = (int)std::lround((2 * MARGINE + CARTA_A) * d);
        MONITORINFO mi{}; mi.cbSize = sizeof(mi);
        if (!GetMonitorInfoW(MonitorFromPoint(ancora, MONITOR_DEFAULTTONEAREST), &mi)) return;
        // (riquadro piu' largo dello schermo, verticale ad alta scala: il limite alto mai sotto quello basso, perche'
        // std::clamp con i limiti invertiti non e' definito, R20261121-003154-S10)
        x0 = std::clamp((int)ancora.x - w / 2, (int)mi.rcWork.left + 4, std::max((int)mi.rcWork.left + 4, (int)mi.rcWork.right - w - 4));
        y0 = std::clamp((int)ancora.y + (int)std::lround(6 * d), (int)mi.rcWork.top + 4, std::max((int)mi.rcWork.top + 4, (int)mi.rcWork.bottom - hh - 4));
        sopraD = sopraC = -1; for (auto& l : luce) l = 0;
        k = 0; uscendo = false; aperto = true; tFuori = 0; t0 = tPrec = vetro::secondi();
        posa();
        ShowWindow(fin.fin, SW_SHOWNOACTIVATE);
        vetro::battito(fin.fin, 1);
        if (registro()) registro()("affianca: riquadro dei layout aperto");
    }
    void chiudi() { if (aperto && !uscendo) { uscendo = true; tOut = vetro::secondi(); vetro::battito(fin.fin, 1); } }
    bool aperta() const { return aperto; }
    HWND di() const { return finestra; }

    // Trascinando una finestra (issue #79: cosi' si arriva anche ai terzi, come in Windows 11): il mouse resta un attimo
    // sul bordo in alto e il riquadro esce li' sotto; la casella si sceglie passandoci sopra e lasciando la finestra. Il
    // mouse e' catturato dalla finestra trascinata, qui non arriva niente: lo guida chi segue il trascinamento
    void mostraTrascinando(HWND h, POINT p, HMONITOR m) {
        MONITORINFO mi{}; mi.cbSize = sizeof(mi);
        if (!GetMonitorInfoW(m, &mi)) return;
        mostra(h, POINT{p.x, mi.rcMonitor.top + (LONG)std::lround(44 * vetro::dpiMonitor(m))}, RECT{}, false);
        if (!aperto) return;
        mon = m; trascina = true;   // (la casella e' sullo schermo del mouse, non su quello della finestra)
    }
    bool trascinando() const { return aperto && !uscendo && trascina; }
    // il mouse e' sul riquadro o nella striscia che lo separa dal bordo in alto: il riquadro resta
    bool vicino(POINT p) const {
        const LONG g = (LONG)std::lround(28 * fin.dpi);
        return MonitorFromPoint(p, MONITOR_DEFAULTTONULL) == mon && p.x >= x0 - g && p.x < x0 + w + g && p.y < y0 + hh + g;
    }
    // la casella sotto il mouse (si accende); false se non ce n'e' una. resto: le altre della stessa disposizione
    bool sceltaTrascinando(POINT p, RECT& z, std::vector<RECT>& resto) {
        int dd = -1, cc = -1; casellaIn((float)(p.x - x0), (float)(p.y - y0), dd, cc);
        sopraD = dd; sopraC = cc;
        if (dd < 0) return false;
        int quante = 0; const Disposizione* ds = disposizioni(quante);
        z = rettMillesimi(mon, ds[dd].p[cc]); resto = altre(dd, cc);
        return true;
    }

    bool messaggio(HWND, UINT m, WPARAM wp, LPARAM l, LRESULT& r) {
        r = 0;
        switch (m) {
            case WM_TIMER: if (wp == 1) passo(); return true;
            case WM_MOUSEMOVE: {
                TRACKMOUSEEVENT te{sizeof(te), TME_LEAVE, fin.fin, 0}; TrackMouseEvent(&te);
                int dd = -1, cc = -1; casellaIn((float)GET_X_LPARAM(l), (float)GET_Y_LPARAM(l), dd, cc);
                if (dd != sopraD || cc != sopraC) { sopraD = dd; sopraC = cc; vetro::battito(fin.fin, 1); }
                return true;
            }
            case WM_MOUSELEAVE: if (sopraD != -1) { sopraD = sopraC = -1; vetro::battito(fin.fin, 1); } return true;
            case WM_LBUTTONUP: {
                int dd = -1, cc = -1; casellaIn((float)GET_X_LPARAM(l), (float)GET_Y_LPARAM(l), dd, cc);
                if (dd >= 0 && cc >= 0 && !uscendo) {
                    int quante = 0; const Disposizione* ds = disposizioni(quante);
                    const RECT z = rettMillesimi(mon, ds[dd].p[cc]);
                    chiudi();
                    if (scelto && IsWindow(finestra)) scelto(finestra, z, mon, altre(dd, cc));
                }
                return true;
            }
            case WM_PAINT: disegna(); return true;
        }
        return false;
    }

private:
    static constexpr float MARGINE = 12, CARTA_L = 92, CARTA_A = 58, SPAZIO = 10, FESSURA = 3;
    vetro::Finestra fin;
    HWND finestra = nullptr; HMONITOR mon = nullptr;
    RECT zonaTasto{};
    bool tastiera = false, aperto = false, uscendo = false, trascina = false;
    int w = 0, hh = 0, x0 = 0, y0 = 0, sopraD = -1, sopraC = -1;
    double k = 0, t0 = 0, tOut = 0, tPrec = 0, tFuori = 0;
    double luce[16] = {};   // per casella (disposizione*4 + casella): quanto e' accesa, 0..1

    bool crea() {
        if (!fin.crea(L"FluidWin.Layout", vetro::procedura<Riquadro>, this, false)) return false;
        return true;
    }
    std::vector<RECT> altre(int dd, int cc) const {
        int quante = 0; const Disposizione* ds = disposizioni(quante);
        std::vector<RECT> r;
        for (int c = 0; c < ds[dd].n; c++) if (c != cc) r.push_back(rettMillesimi(mon, ds[dd].p[c]));
        return r;
    }
    D2D1_RECT_F carta(int i) const {
        const float d = fin.dpi, x = (MARGINE + i * (CARTA_L + SPAZIO)) * d, y = MARGINE * d;
        return {x, y, x + CARTA_L * d, y + CARTA_A * d};
    }
    D2D1_RECT_F casella(int i, int c) const {
        int quante = 0; const Disposizione* ds = disposizioni(quante);
        const D2D1_RECT_F r = carta(i); const float W = r.right - r.left, H = r.bottom - r.top, f = FESSURA * fin.dpi / 2;
        const RECT& p = ds[i].p[c];
        return {r.left + W * p.left / 1000 + f, r.top + H * p.top / 1000 + f, r.left + W * p.right / 1000 - f, r.top + H * p.bottom / 1000 - f};
    }
    void casellaIn(float x, float y, int& dd, int& cc) const {
        int quante = 0; const Disposizione* ds = disposizioni(quante);
        for (int i = 0; i < quante; i++) for (int c = 0; c < ds[i].n; c++) {
            const D2D1_RECT_F r = casella(i, c);
            if (x >= r.left && x < r.right && y >= r.top && y < r.bottom) { dd = i; cc = c; return; }
        }
    }
    void posa() {
        double e, a;
        if (uscendo) { const double u = std::clamp((vetro::secondi() - tOut) / 0.14, 0.0, 1.0); e = 1 - u * u; a = 1 - u; }
        else { e = 1 - std::pow(1 - k, 3); a = std::min(1.0, k * 1.5); }
        fin.posiziona(x0, (int)std::lround(y0 - (1 - e) * 8 * fin.dpi), w, hh, HWND_TOPMOST, SWP_SHOWWINDOW);
        fin.alfa(a);
    }
    void passo() {
        // gia' chiuso: un battito arrivato dopo (era gia' in viaggio) non lo deve rimettere a schermo. Misurato: dopo
        // il clic si chiudeva e a 154 ms ricompariva al suo posto
        if (!aperto) { vetro::fermaBattito(fin.fin, 1); return; }
        const double t = vetro::secondi(), dt = std::clamp(t - tPrec, 0.001, 0.05); tPrec = t;
        bool ancora = false;
        if (uscendo) {
            if (t - tOut >= 0.14) { aperto = uscendo = false; vetro::fermaBattito(fin.fin, 1); ShowWindow(fin.fin, SW_HIDE); return; }
            ancora = true;
        } else if (k < 1) { k = std::min(1.0, (t - t0) / 0.2); ancora = true; }
        int quante = 0; const Disposizione* ds = disposizioni(quante);
        for (int i = 0; i < quante; i++) for (int c = 0; c < ds[i].n; c++) {
            double& l = luce[i * 4 + c]; const double obj = (i == sopraD && c == sopraC) ? 1.0 : (i == sopraD ? 0.35 : 0.0);
            if (std::fabs(l - obj) > 0.01) { l += (obj - l) * std::min(1.0, dt * 18); ancora = true; } else l = obj;
        }
        // chiusura da sola: il mouse fuori dal riquadro e dal tasto per 0,35 s (non con Win+Z), o un clic altrove
        if (!uscendo && trascina) { if (!IsWindow(finestra)) chiudi(); ancora = true; }   // (lo chiude chi segue il trascinamento)
        else if (!uscendo) {
            POINT p; GetCursorPos(&p);
            RECT rr; GetWindowRect(fin.fin, &rr); InflateRect(&rr, 6, 6);
            const bool dentro = PtInRect(&rr, p) || PtInRect(&zonaTasto, p);
            const bool clic = ((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON)) & 0x8000) != 0;
            RECT solo; GetWindowRect(fin.fin, &solo);   // (un clic sul tasto ingrandisci lo chiude: il tasto fa il suo lavoro)
            if ((clic && !PtInRect(&solo, p)) || (GetAsyncKeyState(VK_ESCAPE) & 0x8000) || !IsWindow(finestra)) chiudi();
            else if (!tastiera) {
                if (dentro) tFuori = 0; else if (!tFuori) tFuori = t; else if (t - tFuori > 0.35) chiudi();
            }
            ancora = true;   // (finche' e' aperto si controlla il mouse a ogni fotogramma)
        }
        posa();
        disegna();
        if (!ancora) vetro::fermaBattito(fin.fin, 1);
    }
    void disegna() {
        if (!fin.inizia()) return;
        const D2D1_COLOR_F blu = fin.scuro ? D2D1::ColorF(0.40f, 0.68f, 1.0f, 1) : D2D1::ColorF(0.0f, 0.42f, 0.95f, 1);
        int quante = 0; const Disposizione* ds = disposizioni(quante);
        const float r = 5 * fin.dpi;
        for (int i = 0; i < quante; i++) for (int c = 0; c < ds[i].n; c++) {
            const float l = (float)luce[i * 4 + c];
            const D2D1_COLOR_F base = fin.scuro ? D2D1::ColorF(1, 1, 1, 0.16f) : D2D1::ColorF(0, 0, 0, 0.10f);
            fin.pen->SetColor(D2D1::ColorF(base.r + (blu.r - base.r) * l, base.g + (blu.g - base.g) * l, base.b + (blu.b - base.b) * l, base.a + (1 - base.a) * l));
            fin.rt->FillRoundedRectangle({casella(i, c), r, r}, fin.pen);
        }
        fin.finisci();
    }
};

}  // namespace affianca
