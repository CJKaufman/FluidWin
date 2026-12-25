// Dopo un affiancamento, le altre finestre per riempire lo spazio rimasto (issue #79), come fa Windows: la prima casella
// libera della disposizione si copre di vetro con le miniature delle finestre aperte; un clic ne mette una li', e se
// restano caselle libere il vetro passa alla prossima. Esc, un clic altrove o un'altra finestra in primo piano lo tolgono.
// Il vetro non prende il fuoco e non tocca nessuna finestra: miniature dal vivo di DWM (DwmRegisterThumbnail), e per le
// ridotte a icona l'ultima foto (anteprime::fotoRidotta) o la scritta. Quali finestre e in quale casella lo decide
// fluidwin.cpp (proponiPasso).
#pragma once
#include "vetro.h"
#include "testi.h"
#include "vetrina.h"
#include <dwmapi.h>
#include <windowsx.h>
#include <vector>
#include <string>
#include <functional>
#include <algorithm>
#include <cmath>

namespace affianca {

class Proposte {
public:
    std::function<void(HWND)> scelta;   // clic su una miniatura
    std::function<void()> chiuse;       // tolte senza scegliere (Esc, clic altrove, altra finestra davanti)
    std::function<bool()> valida;       // la disposizione c'e' ancora? (no: il vetro se ne va)
    void (*registro)(const char*) = nullptr;

    ~Proposte() { togliCarte(); for (IDWriteTextFormat* f : {fTitolo, fNome}) if (f) f->Release(); }

    bool aperta() const { return aperto && !uscendo; }

    // Sulla casella (rettangolo visibile, area di lavoro) dello schermo m; sotto: la finestra del dock, che resta sopra;
    // dock: dov'e' il suo vetro (vuoto: nascosto), le miniature non ci finiscono sotto
    bool mostra(const RECT& casella, HMONITOR m, const std::vector<HWND>& finestre, HWND sotto, const RECT& dock) {
        if (!fin.fin && !fin.crea(L"FluidWin.Proposte", vetro::procedura<Proposte>, this, false)) return false;
        togliCarte();
        fin.aggiornaTema();
        const float d = vetro::dpiMonitor(m);
        const int mg = (int)std::lround(8 * d);   // (lo stesso margine dell'anteprima della casella)
        x0 = casella.left + mg; y0 = casella.top + mg;
        w = std::max(80, (int)(casella.right - casella.left) - 2 * mg); h = std::max(80, (int)(casella.bottom - casella.top) - 2 * mg);
        mSu = mGiu = mSx = mDx = 0;
        const RECT vetroR = {x0, y0, x0 + w, y0 + h};
        if (RECT i{}; IntersectRect(&i, &vetroR, &dock)) {
            if (dock.right - dock.left >= dock.bottom - dock.top) {   // (in basso o in alto)
                if (i.top - vetroR.top > vetroR.bottom - i.bottom) mGiu = (float)(vetroR.bottom - i.top); else mSu = (float)(i.bottom - vetroR.top);
            } else if (i.left - vetroR.left > vetroR.right - i.right) mDx = (float)(vetroR.right - i.left);
            else mSx = (float)(i.right - vetroR.left);
        }
        fin.alfa(0);
        fin.posiziona(x0, y0, w, h, sotto && IsWindow(sotto) ? sotto : HWND_TOPMOST);
        fin.dpi = d;
        if (!fTitolo || fDpi != d) {
            for (IDWriteTextFormat** f : {&fTitolo, &fNome}) if (*f) { (*f)->Release(); *f = nullptr; }
            fTitolo = fin.formato(15 * d, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
            fNome = fin.formato(12 * d, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_CENTER);
            fDpi = d;
        }
        disponi((int)finestre.size());
        for (HWND f : finestre) {
            if ((int)carte.size() >= colonne * righe) break;
            if (!IsWindow(f)) continue;
            Carta c; c.h = f; c.ridotta = IsIconic(f) != FALSE;
            wchar_t t[256] = L""; GetWindowTextW(f, t, 256);   // (testo interno: nessun messaggio all'altro processo)
            c.titolo = t[0] ? t : L"—";
            RECT r{};
            if (c.ridotta) { WINDOWPLACEMENT wp{sizeof(wp)}; if (GetWindowPlacement(f, &wp)) r = wp.rcNormalPosition; }
            else GetWindowRect(f, &r);
            c.aspetto = std::clamp((float)std::max(1L, r.right - r.left) / (float)std::max(1L, r.bottom - r.top), 0.3f, 4.0f);
            if (!c.ridotta) { if (FAILED(DwmRegisterThumbnail(fin.fin, f, &c.th))) c.th = nullptr; }
            else if (anteprime::fotoRidotta() && anteprime::fotoRidotta()(f, (int)std::lround(cartaL), c.px, c.pw, c.ph) && c.ph > 0)
                c.aspetto = std::clamp((float)c.pw / (float)c.ph, 0.3f, 4.0f);
            carte.push_back(std::move(c));
        }
        if (carte.empty()) { ShowWindow(fin.fin, SW_HIDE); return false; }
        disponi((int)carte.size());   // (centrate per quante sono davvero)
        for (size_t i = 0; i < carte.size(); i++) {
            mettiMiniatura(i);
            if (registro) {   // (dove sta ogni miniatura sullo schermo: le prove fotografano solo le finestre di prova)
                const D2D1_RECT_F r = carta(i);
                char b[160]; snprintf(b, sizeof(b), "proposte: carta %p %d,%d-%d,%d%s", (void*)carte[i].h, x0 + (int)r.left, y0 + (int)r.top,
                                      x0 + (int)r.right, y0 + (int)r.bottom, !carte[i].ridotta ? "" : carte[i].px.empty() ? " ridotta, senza foto" : " ridotta, con foto");
                registro(b);
            }
        }
        sopra = -1; k = 0; uscendo = false; aperto = true; davanti = nullptr; t0 = tPrec = vetro::secondi();
        disegna();
        ShowWindow(fin.fin, SW_SHOWNOACTIVATE);
        vetro::battito(fin.fin, 1);
        return true;
    }
    void chiudi() { if (aperto && !uscendo) { uscendo = true; tOut = vetro::secondi(); vetro::battito(fin.fin, 1); } }
    void subito() {
        if (!fin.fin) return;
        aperto = uscendo = false;
        vetro::fermaBattito(fin.fin, 1); ShowWindow(fin.fin, SW_HIDE); togliCarte(); fin.sgonfia();
    }

    bool messaggio(HWND, UINT m, WPARAM wp, LPARAM l, LRESULT& r) {
        r = 0;
        switch (m) {
            case WM_TIMER: if (wp == 1) passo(); return true;
            case WM_PAINT: disegna(); return true;
            case WM_MOUSEACTIVATE: r = MA_NOACTIVATE; return true;
            case WM_MOUSEMOVE: {
                TRACKMOUSEEVENT te{sizeof(te), TME_LEAVE, fin.fin, 0}; TrackMouseEvent(&te);
                sopra = cartaIn((float)GET_X_LPARAM(l), (float)GET_Y_LPARAM(l));
                return true;
            }
            case WM_MOUSELEAVE: sopra = -1; return true;
            case WM_LBUTTONUP: {
                if (!aperto || uscendo) return true;
                const int i = cartaIn((float)GET_X_LPARAM(l), (float)GET_Y_LPARAM(l));
                const HWND f = i >= 0 ? carte[(size_t)i].h : nullptr;
                chiudi();
                if (f && IsWindow(f)) { if (scelta) scelta(f); }
                else if (chiuse) chiuse();   // (sul vetro vuoto: no, grazie)
                return true;
            }
        }
        return false;
    }

private:
    struct Carta {
        HWND h = nullptr; std::wstring titolo; bool ridotta = false;
        HTHUMBNAIL th = nullptr; float aspetto = 1.6f;
        std::vector<UINT> px; int pw = 0, ph = 0;           // foto di una ridotta
        ID2D1Bitmap* foto = nullptr; unsigned giro = 0;     // la stessa sulla GPU, per il render target di adesso
        double luce = 0;
    };
    static constexpr float MARGINE = 18, TESTA = 34, SPAZIO = 14, NOME = 24, IDEALE = 250;
    vetro::Finestra fin;
    std::vector<Carta> carte;
    IDWriteTextFormat *fTitolo = nullptr, *fNome = nullptr;
    float fDpi = 0, cartaL = 0, cartaA = 0, ox = 0, oy = 0;
    float mSu = 0, mGiu = 0, mSx = 0, mDx = 0;   // parte del vetro coperta dal dock
    int x0 = 0, y0 = 0, w = 0, h = 0, colonne = 1, righe = 1, quante = 0, sopra = -1;
    bool aperto = false, uscendo = false;
    double k = 0, t0 = 0, tOut = 0, tPrec = 0;
    HWND davanti = nullptr;   // finestra in primo piano quando il vetro si e' assestato

    void togliCarte() {
        for (Carta& c : carte) { if (c.th) DwmUnregisterThumbnail(c.th); if (c.foto) c.foto->Release(); }
        carte.clear();
    }
    // griglia per n miniature: le colonne che le lasciano piu' grandi, mai oltre la misura ideale; se non ci stanno
    // tutte almeno a 110 punti, se ne mostrano quante ne entrano (le prime sono le piu' recenti)
    void disponi(int n) {
        const float d = fin.dpi, s = SPAZIO * d;
        const float W = std::max(40 * d, (float)w - 2 * MARGINE * d - mSx - mDx), H = std::max(40 * d, (float)h - (2 * MARGINE + TESTA) * d - mSu - mGiu);
        n = std::max(1, n);
        auto prova = [&](int q) {
            float meglio = 0, forma = 0;
            for (int c = 1; c <= q; c++) {
                const int r = (q + c - 1) / c;
                const float l = std::min({(W - (float)(c - 1) * s) / (float)c, ((H - (float)(r - 1) * s) / (float)r - NOME * d) * 1.6f, IDEALE * d});
                // (a parita' di misura, la griglia piu' vicina alla forma dello spazio, non una colonna sola)
                const float f = std::fabs(std::log(((float)c * l) / ((float)r * l / 1.6f) * H / W));
                if (l > meglio + 0.5f || (l > meglio - 0.5f && f < forma)) { meglio = l; forma = f; colonne = c; righe = r; }
            }
            return meglio;
        };
        while ((cartaL = prova(n)) < 110 * d && n > 1) n--;
        cartaL = std::max(cartaL, 40 * d); cartaA = cartaL / 1.6f;
        quante = n;
        ox = mSx + ((float)w - mSx - mDx - ((float)colonne * cartaL + (float)(colonne - 1) * s)) / 2;
        oy = mSu + (MARGINE + TESTA) * d + std::max(0.0f, (H - ((float)righe * (cartaA + NOME * d) + (float)(righe - 1) * s)) / 2);
    }
    // spazio della carta i (miniatura e nome); l'ultima riga, se non e' piena, sta al centro
    D2D1_RECT_F carta(size_t i) const {
        const float d = fin.dpi, s = SPAZIO * d;
        const int riga = (int)i / colonne, col = (int)i % colonne, n = std::min(colonne, quante - riga * colonne);
        const float x = ox + ((float)(colonne - n) * (cartaL + s)) / 2 + (float)col * (cartaL + s), y = oy + (float)riga * (cartaA + NOME * d + s);
        return {x, y, x + cartaL, y + cartaA + NOME * d};
    }
    D2D1_RECT_F miniatura(size_t i) const {   // la finestra nella carta, con le sue proporzioni
        const D2D1_RECT_F r = carta(i);
        float l = cartaL, a = cartaL / carte[i].aspetto;
        if (a > cartaA) { a = cartaA; l = cartaA * carte[i].aspetto; }
        const float cx = (r.left + r.right) / 2, cy = r.top + cartaA / 2;
        return {cx - l / 2, cy - a / 2, cx + l / 2, cy + a / 2};
    }
    int cartaIn(float x, float y) const {
        for (size_t i = 0; i < carte.size(); i++) {
            const D2D1_RECT_F r = carta(i);
            if (x >= r.left && x < r.right && y >= r.top && y < r.bottom) return (int)i;
        }
        return -1;
    }
    void mettiMiniatura(size_t i) {
        if (!carte[i].th) return;
        const D2D1_RECT_F r = miniatura(i);
        DWM_THUMBNAIL_PROPERTIES p{};
        p.dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_VISIBLE | DWM_TNP_OPACITY | DWM_TNP_SOURCECLIENTAREAONLY;
        p.rcDestination = {std::lround(r.left), std::lround(r.top), std::lround(r.right), std::lround(r.bottom)};
        p.fVisible = TRUE; p.opacity = 255; p.fSourceClientAreaOnly = FALSE;
        DwmUpdateThumbnailProperties(carte[i].th, &p);
    }
    void passo() {
        if (!aperto) { vetro::fermaBattito(fin.fin, 1); return; }
        const double t = vetro::secondi(), dt = std::clamp(t - tPrec, 0.001, 0.05); tPrec = t;
        if (uscendo) {
            const double u = (t - tOut) / 0.12;
            if (u >= 1) { subito(); return; }
            fin.alfa(1 - u);
            return;
        }
        bool cambia = false;
        if (k < 1) { k = std::min(1.0, (t - t0) / 0.18); fin.alfa(k); }
        for (size_t i = 0; i < carte.size(); i++) {
            double& l = carte[i].luce; const double obj = (int)i == sopra ? 1.0 : 0.0;
            if (std::fabs(l - obj) > 0.01) { l += (obj - l) * std::min(1.0, dt * 18); cambia = true; }
            else if (l != obj) { l = obj; cambia = true; }
        }
        if (cambia) disegna();
        // una finestra proposta chiusa nel frattempo: si toglie il vetro (la griglia non sarebbe piu' vera)
        bool via = valida && !valida();
        for (const Carta& c : carte) if (!IsWindow(c.h)) via = true;
        if (t - t0 > 0.35) {   // (il rilascio e l'attivazione della finestra appena affiancata non contano)
            const HWND f = GetForegroundWindow();
            if (!davanti) davanti = f;
            else if (f && f != davanti) via = true;   // l'utente e' passato ad altro (Alt+Tab, dock, app nuova)
            if (GetAsyncKeyState(VK_ESCAPE) & 0x8000) via = true;
            POINT p{}; const RECT vetroR = {x0, y0, x0 + w, y0 + h};
            if (((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON)) & 0x8000) && GetCursorPos(&p) &&
                !PtInRect(&vetroR, p)) via = true;
        }
        if (via) { chiudi(); if (chiuse) chiuse(); }
    }
    void disegna() {
        if (!aperto || !fin.inizia()) return;
        const float d = fin.dpi;
        fin.testo(testi::t(L"Scegli una finestra per questo spazio", L"Pick a window for this space"), fTitolo,
                  {mSx + MARGINE * d, mSu + MARGINE * d * 0.6f, (float)w - mDx - MARGINE * d, mSu + (MARGINE + TESTA) * d}, fin.inchiostro());
        for (size_t i = 0; i < carte.size(); i++) {
            Carta& c = carte[i];
            const D2D1_RECT_F r = carta(i), m = miniatura(i);
            const float g = 7 * d, l = (float)c.luce;
            if (l > 0.01f) {   // la scelta sotto il mouse: riquadro chiaro attorno
                fin.pen->SetColor(fin.scuro ? D2D1::ColorF(1, 1, 1, 0.16f * l) : D2D1::ColorF(0, 0, 0, 0.10f * l));
                fin.rt->FillRoundedRectangle({{r.left - g, r.top - g, r.right + g, r.bottom + g * 0.4f}, 9 * d, 9 * d}, fin.pen);
            }
            if (!c.th) {
                if (c.foto && c.giro != fin.giroRt) { c.foto->Release(); c.foto = nullptr; }
                if (!c.foto && !c.px.empty()) {
                    fin.rt->CreateBitmap(D2D1::SizeU((UINT32)c.pw, (UINT32)c.ph), c.px.data(), (UINT32)c.pw * 4,
                                         D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE)), &c.foto);
                    c.giro = fin.giroRt;
                }
                if (c.foto) fin.rt->DrawBitmap(c.foto, m);
                else {
                    fin.pen->SetColor(fin.scuro ? D2D1::ColorF(1, 1, 1, 0.08f) : D2D1::ColorF(0, 0, 0, 0.05f));
                    fin.rt->FillRoundedRectangle({m, 8 * d, 8 * d}, fin.pen);
                    fin.testo(c.ridotta ? testi::t(L"Ridotta a icona", L"Minimized") : testi::t(L"Anteprima non disponibile", L"No preview"),
                              fNome, {m.left + 6 * d, m.top, m.right - 6 * d, m.bottom}, fin.inchiostro(0.6f));
                }
            }
            fin.testo(c.titolo, fNome, {r.left, r.bottom - NOME * d, r.right, r.bottom}, fin.inchiostro());
        }
        fin.finisci();
    }
};

}  // namespace affianca
