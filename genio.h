// Effetto "genio" in stile macOS: l'immagine della finestra viene disegnata dalla GPU come una griglia
// che si deforma verso la barra delle applicazioni. Overlay trasparente con Direct3D 11 + DirectComposition.
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dwmapi.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <dxgi1_3.h>
#include <dcomp.h>
#include <d3dcompiler.h>
#include <cmath>
#include <cstring>
#include <vector>
#include <algorithm>
#include <wincodec.h>
#include "stampa.h"
#include "gpu.h"
#include "ritmo.h"
#include "fabbriche.h"
#include <memory>
#include <list>

namespace genio {

// (--prova-present N, solo con --log) per capire chi fa aspettare il Present: 1 = tre superfici in coda invece di due; 2 = il
// genio si presenta come sempre ma vuoto; 3 = vuoto e con un solo punto cambiato (resta solo l'attesa dello schermo)
// 4 = fuori dal principale si aspetta il vblank di quello schermo e il Present non aspetta; 5 = come 4, ma il genio non si
// presenta affatto (restano il dock e la finestra vera)
// 6 = il genio sempre sotto al dock, come fino alla 1.6.2-m (vedi sopraDi); 7 = come 6, col vetro del dock nascosto durante il volo
inline int provaPresent = 0;
// --prova-scheda: la prova della scheda predefinita parte anche se quella degli schermi va bene (con piu' schede)
inline bool provaScheda = false;
inline bool provaSuperfici = false;   // --prova-superfici, solo con --log: vedi dividiSchermi
// --prova-carico-fermo: la foto dell'ingrandimento si carica sul thread principale, com'era prima (per confrontare)
inline bool provaCaricoFermo = false;

// Immagine della finestra catturata, gia' ritagliata alla parte visibile (senza bordi invisibili)
struct Immagine {
    ID3D11ShaderResourceView* srv = nullptr;
    ID3D11Texture2D* tex = nullptr;
    int w = 0, h = 0;
    // colore principale della finestra (0..1), letto dalla foto quando nasce: la tavola della gelatina senza diretta.
    // < 0: non letto (si usa un colore del tema)
    float tinta[3] = {-1, -1, -1};
    // cambia quando si riscrivono i pixel della stessa texture (contenuto vivo): le copie sulle altre schede si rifanno
    unsigned versione = 0;
    void libera() { if (srv) srv->Release(); if (tex) tex->Release(); srv = nullptr; tex = nullptr; }
    Immagine condivisa() const { if (srv) srv->AddRef(); if (tex) tex->AddRef(); return *this; }   // (la stessa texture, da liberare anche lei)
};

// Colore principale di una foto (BGRA, w x h): il piu' frequente, non la media (la media di una pagina bianca con del
// testo nero e' un grigio sporco). Istogramma a 5 bit per canale su circa 40.000 pixel campionati, poi la media vera
// dei pixel di quella casella
inline void coloreFoto(const UINT* px, int w, int h, float out[3]) {
    out[0] = out[1] = out[2] = -1;
    if (!px || w <= 0 || h <= 0) return;
    const int passo = std::max(1, (int)std::sqrt((double)w * h / 40000.0));
    // (contatori a 32 bit: con il passo intero i campioni arrivano a ~160.000, e a 16 bit si saturavano perdendo
    // l'ordine delle frequenze, R20261204-220029-S4)
    std::vector<UINT> conta(32768, 0);
    for (int y = 0; y < h; y += passo) for (int x = 0; x < w; x += passo) {
        const UINT c = px[(size_t)y * w + x];
        conta[((c >> 19) & 31) << 10 | ((c >> 11) & 31) << 5 | ((c >> 3) & 31)]++;
    }
    const UINT migliore = (UINT)(std::max_element(conta.begin(), conta.end()) - conta.begin());
    double r = 0, g = 0, b = 0; size_t n = 0;
    for (int y = 0; y < h; y += passo) for (int x = 0; x < w; x += passo) {
        const UINT c = px[(size_t)y * w + x];
        if ((((c >> 19) & 31) << 10 | ((c >> 11) & 31) << 5 | ((c >> 3) & 31)) != migliore) continue;
        r += (c >> 16) & 0xFF; g += (c >> 8) & 0xFF; b += c & 0xFF; n++;
    }
    if (!n) return;
    out[0] = (float)(r / n / 255); out[1] = (float)(g / n / 255); out[2] = (float)(b / n / 255);
}

struct Vertice { float x, y, u, v; };

// Il dock puo' stare su ogni bordo (impostazione "Posizione"). Le curve verso il dock (genio, caduta) si calcolano
// sempre con il dock in basso, in un sistema "canonico" girato: lato 0 in basso (uguale allo schermo), 1 in alto
// (capovolto), 2 a sinistra, 3 a destra (girati di un quarto); poi i punti tornano sullo schermo
struct P2 { double x, y; };
inline P2 canonico(int lato, double x, double y) {
    switch (lato) {
        case 1: return {x, -y};
        case 2: return {y, -x};
        case 3: return {y, x};
        default: return {x, y};
    }
}
inline P2 dalCanonico(int lato, double x, double y) {   // l'inversa
    switch (lato) {
        case 1: return {x, -y};
        case 2: return {-y, x};
        case 3: return {y, x};
        default: return {x, y};
    }
}
inline RECT rettCanonico(int lato, const RECT& r) {
    const P2 a = canonico(lato, r.left, r.top), b = canonico(lato, r.right, r.bottom);
    return {(LONG)std::lround(std::min(a.x, b.x)), (LONG)std::lround(std::min(a.y, b.y)), (LONG)std::lround(std::max(a.x, b.x)), (LONG)std::lround(std::max(a.y, b.y))};
}
// frazioni (a da sinistra a destra, b dall'alto in basso) del sistema canonico -> coordinate della foto vera
inline void uvDalCanonico(int lato, float a, float b, float& u, float& v) {
    switch (lato) {
        case 1: u = a; v = 1 - b; break;
        case 2: u = 1 - b; v = a; break;
        case 3: u = b; v = a; break;
        default: u = a; v = b;
    }
}

// Cosa disegnare in un fotogramma
struct Elemento {
    const Immagine* img;
    RECT finestra;     // rettangolo visibile della finestra a schermo (coordinate schermo)
    RECT icona;        // dove entra nella barra (coordinate schermo)
    double p;          // 0 = finestra intera, 1 = dentro la barra
    double alfa;       // opacita' complessiva
    // in alternativa alla curva del genio: una griglia gia' deformata (finestre gelatinose), colonne x righe vertici
    const Vertice* maglia = nullptr;
    int colonne = 0, righe = 0;
    bool ombra = false;   // disegna solo l'ombra morbida attorno al rettangolo della foto (uv fuori da 0..1)
    double alza = 0;      // ombra: 0 = finestra posata (come l'ombra di Windows), 1 = sollevata (piu' morbida e raccolta)
    // ombra: misura a schermo del rettangolo, se la foto non e' alla sua misura (0: quella della foto). Lo shader misura
    // l'ombra in pixel di questa misura; con la foto, nello zoom l'ombra seguiva quale foto c'era sotto e all'arrivo
    // della nuova (la finestra ingrandita) si stringeva di colpo a un terzo (misurato, audit 1.5.0 G-01)
    double ombraW = 0, ombraH = 0;
    double raggio = -1;   // angoli in pixel della foto (< 0: raggioAngoli)
    double raggioY = -1;  // ... in verticale, se la foto e' stirata diversamente nei due versi (< 0: come raggio)
    // parte della foto usata dalla griglia (uv da 0 a questi valori): la foto ritagliata invece che stirata. Gli angoli
    // arrotondati vanno sul bordo della parte usata, non su quello della foto
    double finU = 1, finV = 1;
    double sfumaX = 0, sfumaY = 0;   // pixel della foto su cui sfuma il suo bordo destro/basso, se finisce prima della griglia
    int lato = 0;         // bordo della barra (del dock) per la curva del genio: 0 in basso, 1 in alto, 2 a sinistra, 3 a destra
    // tavola (gelatina senza diretta): 0 la foto, 1 una tavola del colore tinta col logo di FluidWin incavato al centro,
    // largo logo pixel della foto (0: senza logo). In mezzo la foto sfuma nella tavola
    double vuoto = 0;
    float tinta[3] = {0, 0, 0};
    double logo = 0;
    // solo sulla superficie di questo schermo (vuoto: su tutte quelle che tocca). L'ombra di una finestra ingrandita finisce
    // sullo schermo accanto, dove Windows non la mostra: con due schede la seconda disegnava per quella striscia
    RECT solo{};
    bool bordo = false;   // maglia deformata: lati sfumati su un pixel dello schermo (senza, inclinati sono a scalini)
};

static const int RIGHE = 160;   // righe della griglia: piu' righe = curve piu' morbide

struct Costanti { float origine[2]; float dimensione[2]; float alfa; float raggio; float texDim[2]; float ombra; float pad[3]; float estensione[2]; float sfumaBordo[2]; float tinta[4]; float logo[4]; };

static const char* SHADER = R"(
cbuffer C : register(b0) { float2 origine; float2 dimensione; float alfa; float raggio; float2 texDim; float ombra; float alza; float raggioY; float bordo; float2 estensione; float2 sfumaBordo; float4 tinta; float4 logo; };
Texture2D tex : register(t0);
Texture2D logoTex : register(t1);   // maschera del logo di FluidWin (alfa), quadrata
SamplerState camp : register(s0);
// tavola della gelatina senza diretta: il colore della finestra e, al centro, il logo incavato (un po' piu' scuro,
// con un filo d'ombra sul bordo in alto e un filo di luce su quello in basso, come inciso). Su colori molto scuri
// "piu' scuro" non si vedrebbe: li' il logo e' un po' piu' chiaro
float3 tavola(float2 px, float2 E) {
    float3 t = tinta.rgb;
    if (logo.x <= 0) return t;
    float2 luv = (px - E * 0.5) / logo.x + 0.5;
    if (any(luv < 0) || any(luv > 1)) return t;
    float d = 1.2 / logo.x;   // ~1 pixel a schermo
    float m = logoTex.Sample(camp, luv).a;
    float su = logoTex.Sample(camp, luv - float2(0, d)).a, giu = logoTex.Sample(camp, luv + float2(0, d)).a;
    float lum = dot(t, float3(0.299, 0.587, 0.114));
    float3 pieno = lum > 0.16 ? t * 0.86 : t + 0.07;
    float3 c = lerp(t, pieno, m);
    c = lerp(c, c * 0.72, saturate(m - su) * 0.9);         // ombra in alto, dentro l'incavo
    c = lerp(c, min(c + 0.18, 1), saturate(m - giu) * 0.7);   // luce in basso
    return c;
}
struct VO { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
VO vs(float2 p : POSITION, float2 uv : TEXCOORD0) {
    VO o;
    o.pos = float4((p.x - origine.x) / dimensione.x * 2.0 - 1.0, 1.0 - (p.y - origine.y) / dimensione.y * 2.0, 0, 1);
    o.uv = uv;
    return o;
}
float4 ps(VO i) : SV_TARGET {
    float4 c = tex.Sample(camp, i.uv);
    float2 px = i.uv * texDim;
    // quanti pixel della foto passano in un pixel dello schermo, per i lati della maglia deformata (vedi bordo)
    float2 passo = float2(length(float2(ddx(px.x), ddy(px.x))), length(float2(ddx(px.y), ddy(px.y))));
    if (ombra > 0.5) {
        // ombra attorno al rettangolo arrotondato della foto. Posata somiglia a quella di Windows 11 (piu' scura e
        // lunga sotto); sollevata si fa piu' chiara, piu' sfumata e quasi uguale su tutti i lati
        float a0 = lerp(0.20, 0.13, alza), tau = lerp(10.0, 16.0, alza), giu = lerp(7.0, 3.0, alza);
        float2 c = texDim * 0.5;
        float r = min(raggio, min(c.x, c.y));   // (un rettangolo piu' piccolo di due raggi: angoli non rovesciati)
        float2 q = abs(px - float2(0, giu) - c) - (c - r);
        float d = length(max(q, 0)) + min(max(q.x, q.y), 0) - r;
        float s = alfa * a0 * exp(-max(d, 0) / tau);
        return float4(0, 0, 0, s);
    }
    // angoli arrotondati come le finestre di Windows 11 (ellittici nella foto se e' stirata: tondi sullo schermo)
    float2 E = texDim * estensione;   // (parte della foto usata: ritagliata, gli angoli vanno sul suo bordo)
    float2 q = min(px, E - px);
    float2 r2 = float2(raggio, raggioY > 0 ? raggioY : raggio);
    float m = 1.0;
    if (q.x < r2.x && q.y < r2.y) {
        float2 d = (r2 - q) / max(r2, 0.001);
        // distanza dal bordo dell'ellisse, in pixel a schermo circa (il raggio piu' piccolo fa da scala)
        m = saturate((1.0 - length(d)) * min(r2.x, r2.y) + 0.5);
    }
    // le foto sono opache (alfa 1); le immagini vive di Windows.Graphics.Capture sono premoltiplicate, con il bordo
    // sottile di DWM semitrasparente e gli angoli gia' tondi: si rispetta la loro trasparenza
    // fuori dalla foto (uv oltre 1: una foto che sfuma sopra l'altra non si ingrandisce, vedi elementiZoom) non c'e'
    // niente; il bordo dove finisce sfuma su sfumaBordo pixel (mezzo pixel se 0), cosi' sulla foto di sotto non
    // resta un taglio netto
    float2 fb = max(sfumaBordo, 0.5);
    if (bordo > 0.5) {
        // distanza vera dai lati, in pixel dello schermo (la maglia arriva un po' oltre la foto, vedi allargata): a
        // finestra dritta i pixel dentro restano pieni e quelli fuori vuoti, inclinata il lato sfuma su un pixel
        float2 s = saturate(min(px, E - px) / max(passo, 0.0001) + 0.5);
        m = min(m, min(s.x, s.y));
    }
    else m *= saturate((texDim.x - px.x) / fb.x + 0.5 / fb.x) * saturate((texDim.y - px.y) / fb.y + 0.5 / fb.y);
    if (tinta.a > 0) c = lerp(c, float4(tavola(px, E), 1), tinta.a);   // (foto opaca: c.rgb e' anche premoltiplicato)
    float a = m * alfa;
    return float4(c.rgb * a, c.a * a);
}
)";

class Motore {
public:
    HWND finestra = nullptr;
    POINT origine{};
    int W = 0, H = 0;
    bool visibile = false;
    // ritocco della foto prima di caricarla (FluidWin ci disegna sopra la capsula dei tasti): px = BGRA w x h
    void (*ritocco)(HWND, const RECT& visibile, int w, int h, unsigned int* px) = nullptr;
    HWND sotto = nullptr;   // finestra (topmost) sotto cui mettere l'overlay: la piu' bassa del dock
    float raggioAngoli = 8;  // px: angoli arrotondati delle foto (come le finestre)
    // la parte visibile della finestra si vede tutta sullo schermo, senza nulla sopra (deciso da FluidWin)
    bool (*scoperta)(HWND, const RECT& visibile) = nullptr;
    bool fotoDaSchermo = false;  // l'ultima foto e' stata presa dallo schermo (non da PrintWindow)

    // Piu' schede video (audit sul doppio schermo, causa A): una superficie sola, grande quanto tutti gli schermi e
    // disegnata dalla scheda predefinita, sugli schermi collegati a un'altra scheda passa intera da una scheda
    // all'altra a ogni fotogramma (i rettangoli sporchi li' non bastano). Misurato con RX 7700 XT + Vega 11, due
    // schermi a 144 Hz: 46-50 fotogrammi al secondo sullo schermo della Vega, 144 disegnando sulla Vega. Quindi ogni
    // scheda con schermi suoi ha il suo Motore (altri), grande quanto i suoi schermi; questo resta il principale e
    // tiene le foto. Una finestra a cavallo la disegnano tutti e due, ognuno la sua parte: nessun passaggio da fare
    // mentre la si trascina. Con una scheda sola altri e' vuoto e non cambia niente
    std::vector<std::unique_ptr<Motore>> altri;
    double disturboFino = 0;      // fino a qui (ritmo::adesso) altre animazioni di FluidWin rallentano: vedi contaFotogramma
    HMONITOR ritmoSu = nullptr;   // lo schermo dove si anima: la sua superficie da' il ritmo (Present che aspetta)
    bool unaSola = false;         // --genio-una-gpu: tutto sulla scheda predefinita, come prima (per confrontare)
    void (*registro)(const char*) = nullptr;

    // g e zona: solo per le superfici delle altre schede (vedi altri)
    bool inizializza(HINSTANCE inst, const gpu::Condivisa* g = nullptr, const RECT* zona = nullptr) {
        istanza = inst; secondario = g != nullptr;
        const gpu::Condivisa base = g ? *g : gpu::condivisa();
        std::vector<Gruppo> gruppi;
        if (zona) area = *zona; else area = dividiSchermi(gruppi);
        WNDCLASSW wc{}; wc.hInstance = inst; wc.lpszClassName = L"FluidWin.Genio";
        wc.lpfnWndProc = [](HWND h, UINT m, WPARAM w, LPARAM l) -> LRESULT {
            if (m == WM_CLOSE) return 0;   // mai distrutta da WM_CLOSE
            if (m == WM_TIMER && w == 1) {
                KillTimer(h, 1);
                if (auto* g = reinterpret_cast<Motore*>(GetWindowLongPtrW(h, GWLP_USERDATA))) g->riduciSuperficieRiposo();
                return 0;
            }
            return DefWindowProcW(h, m, w, l);
        };
        RegisterClassW(&wc);
        origine = {area.left, area.top};
        W = area.right - area.left; H = area.bottom - area.top;
        finestra = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE |
                                   WS_EX_TRANSPARENT | WS_EX_LAYERED,
                                   wc.lpszClassName, L"", WS_POPUP, -32000, -32000, 1, 1, nullptr, nullptr, inst, nullptr);
        if (!finestra) return false;
        SetWindowLongPtrW(finestra, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        SetLayeredWindowAttributes(finestra, 0, 255, LWA_ALPHA);
        BOOL niente = TRUE;   // nessuna animazione nativa di comparsa per l'overlay
        DwmSetWindowAttribute(finestra, DWMWA_TRANSITIONS_FORCEDISABLED, &niente, sizeof(niente));
        ShowWindow(finestra, SW_SHOWNOACTIVATE);   // sempre mostrata, ma 1x1 fuori schermo

        // la device di Direct3D condivisa con il dock (gpu.h): una sola per tutto FluidWin
        dev = base.dev; ctx = base.ctx;
        if (!dev) return false;
        dev->AddRef(); ctx->AddRef();
        // Ogni passo puo' fallire (memoria video finita, driver che si riavvia): un errore qui deve dare false (il
        // chiamante ripiega sull'animazione a molla), mai un puntatore nullo usato alla riga dopo (audit FW-AUDIT-004).
        // Quelli locali si rilasciano qui; quelli gia' salvati nei membri restano fino all'uscita (succede una volta,
        // all'avvio, e senza genio non si riprova)
        IDXGIDevice* dd = nullptr;
        if (FAILED(dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dd)) || !dd) return false;
        { IDXGIDevice1* d1 = nullptr; if (SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice1), (void**)&d1))) { d1->SetMaximumFrameLatency(provaPresent == 1 ? 2 : 1); d1->Release(); } }   // latenza minima: un solo fotogramma in coda
        IDXGIFactory2* fab = nullptr;
        if (FAILED(CreateDXGIFactory2(0, __uuidof(IDXGIFactory2), (void**)&fab))) { dd->Release(); return false; }
        DXGI_SWAP_CHAIN_DESC1 sd{};
        sd.Width = W; sd.Height = H; sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM; sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount = provaPresent == 1 ? 3 : 2;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL; sd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        const HRESULT hsc = fab->CreateSwapChainForComposition(dev, &sd, nullptr, &sc);
        fab->Release();
        if (FAILED(hsc)) { dd->Release(); return false; }
        const HRESULT hdc = DCompositionCreateDevice(dd, __uuidof(IDCompositionDevice), (void**)&dcomp);
        dd->Release();
        if (FAILED(hdc)) return false;
        if (FAILED(dcomp->CreateTargetForHwnd(finestra, TRUE, &target)) || FAILED(dcomp->CreateVisual(&visual))) return false;
        visual->SetContent(sc);
        target->SetRoot(visual);
        dcomp->Commit();

        ID3D11Texture2D* bb = nullptr;
        if (FAILED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb)) || !bb) return false;
        const HRESULT hrt = dev->CreateRenderTargetView(bb, nullptr, &rtv); bb->Release();
        if (FAILED(hrt)) return false;
        SetTimer(finestra, 1, 15000, nullptr);   // se resta inattivo per 15 s riduce i buffer a 64x64

        ID3DBlob *bvs = nullptr, *bps = nullptr, *err = nullptr;
        if (FAILED(D3DCompile(SHADER, strlen(SHADER), nullptr, nullptr, nullptr, "vs", "vs_4_0", 0, 0, &bvs, &err))) { if (err) err->Release(); return false; }
        if (FAILED(D3DCompile(SHADER, strlen(SHADER), nullptr, nullptr, nullptr, "ps", "ps_4_0", 0, 0, &bps, &err))) { if (err) err->Release(); bvs->Release(); return false; }
        dev->CreateVertexShader(bvs->GetBufferPointer(), bvs->GetBufferSize(), nullptr, &vs);
        dev->CreatePixelShader(bps->GetBufferPointer(), bps->GetBufferSize(), nullptr, &ps);
        D3D11_INPUT_ELEMENT_DESC el[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
        };
        dev->CreateInputLayout(el, 2, bvs->GetBufferPointer(), bvs->GetBufferSize(), &layout);
        bvs->Release(); bps->Release();

        D3D11_BUFFER_DESC vb{}; vb.ByteWidth = sizeof(Vertice) * RIGHE * 2; vb.Usage = D3D11_USAGE_DYNAMIC;
        vb.BindFlags = D3D11_BIND_VERTEX_BUFFER; vb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        dev->CreateBuffer(&vb, nullptr, &vbuf);
        D3D11_BUFFER_DESC cb{}; cb.ByteWidth = sizeof(Costanti); cb.Usage = D3D11_USAGE_DYNAMIC;
        cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER; cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        dev->CreateBuffer(&cb, nullptr, &cbuf);
        D3D11_SAMPLER_DESC sm{}; sm.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sm.AddressU = sm.AddressV = sm.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; sm.MaxLOD = D3D11_FLOAT32_MAX;
        dev->CreateSamplerState(&sm, &camp);
        D3D11_BLEND_DESC bd{}; bd.RenderTarget[0].BlendEnable = TRUE;
        bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE; bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE; bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD; bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        dev->CreateBlendState(&bd, &blend);
        D3D11_RASTERIZER_DESC rd{}; rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE;
        dev->CreateRasterizerState(&rd, &rast);
        // (le Create* qui sopra lasciano nullptr se falliscono: il disegno li usa tutti senza altri controlli)
        if (!(vs && ps && layout && vbuf && cbuf && camp && blend && rast)) return false;
        scalda();
        if (!secondario) creaAltri(gruppi);
        return true;
    }

    // Fotografa la finestra (anche app DirectX/Chromium) e la carica sulla GPU, ritagliata alla parte visibile
    // daSchermo: se la finestra si vede intera e scoperta la foto si prende dallo schermo, senza PrintWindow
    // (che la fa ridisegnare tutta: su Chromium e simili si vede un lampo)
    bool cattura(HWND h, const RECT& visibile, Immagine& out, bool daSchermo = false) {
        RECT wr; if (!GetWindowRect(h, &wr)) return false;
        const int ww = wr.right - wr.left, wh = wr.bottom - wr.top;
        if (ww <= 0 || wh <= 0) return false;
        BITMAPINFO bi{}; bi.bmiHeader.biSize = sizeof(bi.bmiHeader); bi.bmiHeader.biWidth = ww; bi.bmiHeader.biHeight = -wh;
        bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HDC scr = GetDC(nullptr);
        HBITMAP dib = CreateDIBSection(scr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dib || !bits) { if (dib) DeleteObject(dib); ReleaseDC(nullptr, scr); return false; }   // finestra enorme o memoria finita
        HDC mem = CreateCompatibleDC(scr);
        HGDIOBJ vecchio = SelectObject(mem, dib);
        BOOL ok = FALSE;
        if (daSchermo && scoperta && scoperta(h, visibile) && BitBlt(mem, 0, 0, ww, wh, scr, wr.left, wr.top, SRCCOPY)) { ok = TRUE; fotoDaSchermo = true; }
        else {
            // PrintWindow con un limite di tempo (un'app bloccata non deve fermare FluidWin)
            std::vector<UINT> st;
            if (stampa::finestra(h, ww, wh, st)) { memcpy(bits, st.data(), st.size() * sizeof(UINT)); ok = TRUE; }
        }
        GdiFlush();
        // foto nera o non riuscita (alcune app non si lasciano fotografare): se la finestra e' davvero visibile in
        // primo piano la si copia dallo schermo, com'e' adesso
        auto quasiNera = [&]() {
            size_t c = 0, n = 0;
            for (int y = 0; y < wh; y += 16) for (int x = 0; x < ww; x += 16) { n++; c += (((const UINT*)bits)[(size_t)y * ww + x] & 0xFFFFFF) != 0; }
            return c * 200 < n * 1 + 1 || !ok;
        };
        if (quasiNera()) {
            const POINT centro = {(visibile.left + visibile.right) / 2, (visibile.top + visibile.bottom) / 2};
            HWND sopra = WindowFromPoint(centro);
            // (solo se e' davvero opaca: una finestra resa quasi trasparente da FluidWin mentre la anima e' ancora
            // "sotto il punto", ma sullo schermo si vede la foto o lo sfondo, non lei: R20261114-022427-S8)
            COLORREF k = 0; BYTE alfa = 255; DWORD fl = 0;
            const bool opaca = !(GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_LAYERED) || (GetLayeredWindowAttributes(h, &k, &alfa, &fl) && (!(fl & LWA_ALPHA) || alfa == 255));
            // (e scoperta per intero, non solo al centro: con un'altra app sopra un angolo, i suoi pixel finivano nella
            // foto e ricomparivano durante l'animazione, R20261121-003154-S4)
            if (opaca && sopra && GetAncestor(sopra, GA_ROOT) == h && (!scoperta || scoperta(h, visibile)) && BitBlt(mem, 0, 0, ww, wh, scr, wr.left, wr.top, SRCCOPY)) { GdiFlush(); ok = TRUE; fotoDaSchermo = true; }
        }
        const bool fatto = ok && carica(h, visibile, wr, (const UINT*)bits, out);
        SelectObject(mem, vecchio); DeleteDC(mem); DeleteObject(dib); ReleaseDC(nullptr, scr);
        return fatto;
    }

    // (senza stato: anche da un altro thread, vedi Carico)
    static bool ritaglia(const RECT& visibile, const RECT& wr, const UINT* bits, std::vector<UINT>& px, int& vw, int& vh) {
        const int ww = wr.right - wr.left, wh = wr.bottom - wr.top;
        const int sx = std::clamp((int)(visibile.left - wr.left), 0, ww), sy = std::clamp((int)(visibile.top - wr.top), 0, wh);
        vw = std::min((int)(visibile.right - visibile.left), ww - sx); vh = std::min((int)(visibile.bottom - visibile.top), wh - sy);
        if (!bits || vw <= 0 || vh <= 0) return false;
        px.resize((size_t)vw * vh);
        size_t colorati = 0;
        for (int y = 0; y < vh; y++) {
            const UINT* riga = bits + (size_t)(sy + y) * ww + sx;
            for (int x = 0; x < vw; x++) { px[(size_t)y * vw + x] = riga[x] | 0xFF000000u; colorati += (riga[x] & 0xFFFFFF) != 0; }   // opaca
        }
        // foto tutta nera: la finestra non era ancora disegnata, meglio l'animazione a molla
        if (colorati * 200 < px.size()) return false;
        // il bordo di 1 pixel lo disegna DWM: nella foto resta nero, e animando si vedeva una riga scura attorno
        // alla finestra. Diventa il colore appena dentro, un po' piu' scuro (come il bordo vero, grigio)
        if (vw > 2 && vh > 2) {
            auto bordo = [&](size_t i, size_t dentro) {
                if ((px[i] & 0xF8F8F8u) != 0) return;   // non nero: lo ha disegnato l'app
                const UINT c = px[dentro];
                px[i] = 0xFF000000u | ((((c >> 16) & 0xFF) * 13 / 16) << 16) | ((((c >> 8) & 0xFF) * 13 / 16) << 8) | ((c & 0xFF) * 13 / 16);
            };
            for (int x = 0; x < vw; x++) {
                bordo((size_t)x, (size_t)vw + x);
                bordo((size_t)(vh - 1) * vw + x, (size_t)(vh - 2) * vw + x);
            }
            for (int y = 0; y < vh; y++) {
                bordo((size_t)y * vw, (size_t)y * vw + 1);
                bordo((size_t)y * vw + vw - 1, (size_t)y * vw + vw - 2);
            }
        }
        return true;
    }

    // Foto caricata fuori dal thread principale. Ritagliarla e mandarla alle schede ferma il ciclo per 12-16 ms a schermo
    // intero (RX 7700 XT + Vega 11, due schede da riempire), due fotogrammi a 144 Hz nel mezzo dell'ingrandimento. Le
    // texture si creano gia' piene (creare risorse si puo' da ogni thread, non usa il contesto), una per scheda. Senza
    // mipmap: servirebbe il contesto, e nell'ingrandimento la foto non si rimpicciolisce mai, si taglia (elementiZoom)
    struct Carico {
        RECT visibile{}, wr{};
        std::vector<UINT> px;
        std::vector<ID3D11Device*> dev; std::vector<Immagine> img;
        bool ok = false; double ms = 0;
        HANDLE fatto = nullptr; LONG rif = 2;
    };
    static void lasciaCarico(Carico* c) {   // (chi finisce per ultimo libera)
        if (!c || InterlockedDecrement(&c->rif)) return;
        for (Immagine& i : c->img) i.libera();
        for (ID3D11Device* d : c->dev) d->Release();
        CloseHandle(c->fatto); delete c;
    }
    static DWORD WINAPI threadCarico(LPVOID p) {
        Carico* c = (Carico*)p;
        const double t0 = ritmo::adesso();
        try {
            std::vector<UINT> q; int w = 0, h = 0;
            if (ritaglia(c->visibile, c->wr, c->px.data(), q, w, h)) {
                float tinta[3]; coloreFoto(q.data(), w, h, tinta);
                D3D11_TEXTURE2D_DESC td{}; td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
                td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                const D3D11_SUBRESOURCE_DATA sd{q.data(), (UINT)w * 4, 0};
                for (size_t i = 0; i < c->dev.size(); i++) {
                    Immagine& m = c->img[i];
                    if (FAILED(c->dev[i]->CreateTexture2D(&td, &sd, &m.tex))) { m.tex = nullptr; continue; }
                    if (FAILED(c->dev[i]->CreateShaderResourceView(m.tex, nullptr, &m.srv)) || !m.srv) { m.libera(); continue; }
                    m.w = w; m.h = h; std::copy(tinta, tinta + 3, m.tinta);
                }
                c->ok = c->img[0].srv != nullptr;
            }
            std::vector<UINT>().swap(c->px);
        } catch (const std::bad_alloc&) { c->ok = false; }
        c->ms = (ritmo::adesso() - t0) * 1000;
        SetEvent(c->fatto);
        lasciaCarico(c);
        return 0;
    }
    // px: tutta la finestra (wr), si prende. nullptr = non partito (px resta al chiamante)
    Carico* avviaCarico(const RECT& visibile, const RECT& wr, std::vector<UINT>& px) {
        if (provaCaricoFermo || ritocco || !dev || perso || px.size() != (size_t)std::max(0L, wr.right - wr.left) * std::max(0L, wr.bottom - wr.top)) return nullptr;
        Carico* c = new Carico;
        c->visibile = visibile; c->wr = wr;
        c->fatto = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!c->fatto) { delete c; return nullptr; }
        c->dev.push_back(dev);
        for (auto& m : altri) if (RECT x; m->dev != dev && IntersectRect(&x, &visibile, &m->area)) c->dev.push_back(m->dev);
        for (ID3D11Device* d : c->dev) d->AddRef();
        c->img.resize(c->dev.size());
        c->px.swap(px);
        if (!pool::lancia(threadCarico, c, THREAD_PRIORITY_ABOVE_NORMAL)) { c->px.swap(px); c->rif = 1; lasciaCarico(c); return nullptr; }
        return c;
    }
    static bool caricoPronto(const Carico* c) { return WaitForSingleObject(c->fatto, 0) == WAIT_OBJECT_0; }
    // (solo se pronto) la foto in out e le sue copie alle altre schede
    bool prendiCarico(Carico* c, Immagine& out) {
        const bool ok = c->ok;
        if (ok) {
            out.libera(); out = c->img[0]; c->img[0] = {};
            for (size_t i = 1; i < c->img.size(); i++) for (auto& m : altri) {
                if (m->dev != c->dev[i] || !c->img[i].srv) continue;   // (scheda cambiata intanto: la copia si rifa' da fotoMia)
                out.tex->AddRef();
                m->copie.push_back({out.tex, c->img[i], nullptr, false, 0}); c->img[i] = {};
            }
        }
        lasciaCarico(c);
        return ok;
    }
    // Una foto senza mipmap che ora si rimpicciolira' (dall'ingrandimento al genio verso il dock): se ne fa una con
    void dalleMip(Immagine& i) {
        if (!i.tex) return;
        D3D11_TEXTURE2D_DESC td{}; i.tex->GetDesc(&td);
        Immagine n;
        if (td.MipLevels != 1 || !creaImmagine(i.w, i.h, n)) return;
        ctx->CopySubresourceRegion(n.tex, 0, 0, 0, 0, i.tex, 0, nullptr);
        ctx->GenerateMips(n.srv);
        std::copy(i.tinta, i.tinta + 3, n.tinta);
        i.libera(); i = n;
    }

    // Pixel di tutta la finestra (rettangolo wr, BGRA riga per riga) -> foto della parte visibile sulla GPU, con il
    // ritocco (la capsula). false se e' quasi tutta nera (la finestra non era ancora disegnata)
    // conMip = false: una foto che si disegna solo a misura piena (lo schermo dietro una finestra che nasce): niente
    // catena di mipmap, che costava un terzo di memoria video in piu' e un GenerateMips a ogni finestra nata
    bool carica(HWND h, const RECT& visibile, const RECT& wr, const UINT* bits, Immagine& out, bool conMip = true) {
        std::vector<UINT> px; int vw = 0, vh = 0;
        if (!ritaglia(visibile, wr, bits, px, vw, vh)) return false;
        float tinta[3];
        coloreFoto(px.data(), vw, vh, tinta);   // (prima della capsula dei tasti, che non e' della finestra; ~0,2 ms)
        if (ritocco) ritocco(h, visibile, vw, vh, (unsigned int*)px.data());
        if (!creaImmagine(vw, vh, out, conMip)) return false;
        std::copy(tinta, tinta + 3, out.tinta);
        ctx->UpdateSubresource(out.tex, 0, nullptr, px.data(), vw * 4, 0);
        if (conMip) ctx->GenerateMips(out.srv);   // rimpicciolita resta morbida, senza sfarfallio
        // la foto di una finestra su uno schermo di un'altra scheda va subito anche li': i pixel sono gia' qui
        for (auto& m : altri) if (RECT x; m->dev != dev && IntersectRect(&x, &visibile, &m->area)) m->copiaDaPixel(out, px.data(), conMip);
        return true;
    }

    // Superficie per una foto che verra' riempita dal chiamante, anche direttamente dalla cattura GPU.
    // (conMip = false: un livello solo, e niente rifaiMips su questa immagine)
    bool creaImmagine(int larghezza, int altezza, Immagine& out, bool conMip = true) {
        out.libera(); out.versione = 0;
        out.tinta[0] = out.tinta[1] = out.tinta[2] = -1;
        D3D11_TEXTURE2D_DESC td{}; td.Width = larghezza; td.Height = altezza; td.MipLevels = conMip ? 0 : 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | (conMip ? D3D11_BIND_RENDER_TARGET : 0);
        td.MiscFlags = conMip ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &out.tex))) return false;
        // (senza vista la foto non c'e': prima una vista nulla andava a GenerateMips e la foto risultava pronta, S5)
        if (FAILED(dev->CreateShaderResourceView(out.tex, nullptr, &out.srv)) || !out.srv) { out.libera(); return false; }
        out.w = larghezza; out.h = altezza;
        return true;
    }

    // Texture di un solo colore (LATO_TINTA x LATO_TINTA), per disegnare riquadri pieni con lo stesso shader delle
    // foto (angoli arrotondati compresi): il "chip" della riduzione a icona. r, g, b, a da 0 a 1; si salva
    // premoltiplicata, come lo shader si aspetta
    static const int LATO_TINTA = 64;
    bool tinta(float r, float g, float b, float a, Immagine& out) {
        out.libera();
        const UINT c = ((UINT)std::lround(a * 255) << 24) | ((UINT)std::lround(r * a * 255) << 16) | ((UINT)std::lround(g * a * 255) << 8) | (UINT)std::lround(b * a * 255);
        std::vector<UINT> px((size_t)LATO_TINTA * LATO_TINTA, c);
        D3D11_TEXTURE2D_DESC td{}; td.Width = LATO_TINTA; td.Height = LATO_TINTA; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA sd{px.data(), (UINT)(LATO_TINTA * 4), 0};
        if (FAILED(dev->CreateTexture2D(&td, &sd, &out.tex))) return false;
        if (FAILED(dev->CreateShaderResourceView(out.tex, nullptr, &out.srv))) { out.libera(); return false; }
        out.w = out.h = LATO_TINTA;
        return true;
    }

    // Fuori dalle animazioni la finestra e' 1x1 e fuori schermo: una finestra in primo piano grande quanto lo schermo
    // farebbe credere a Windows che sia aperta un'app a schermo intero (e per esempio silenzierebbe le notifiche).
    // Resta pero' sempre "mostrata": cosi' per attivarla basta allargarla, senza il ritardo di una nuova comparsa.
    // Dopo 15 s di inattivita' anche la swap chain scende a 64x64 (un colpo solo, 0 Hz dopo), liberando la VRAM.
    void mostra(bool si) {
        if (si == visibile) return;
        visibile = si;
        if (si) {
            KillTimer(finestra, 1);
            ripristinaSuperficie();
            // sotto al dock (se la finestra e' ancora valida; altrimenti ripiega su HWND_TOPMOST)
            posizionaSopra(SWP_NOACTIVATE | SWP_SHOWWINDOW);
        } else {
            SetWindowPos(finestra, nullptr, -32000, -32000, 1, 1, SWP_NOACTIVATE | SWP_NOZORDER);
            SetTimer(finestra, 1, 15000, nullptr);
            liberaCopie();
            for (auto& m : altri) m->mostra(false);
            if (!secondario) { togliVecchia(); applicaScelta(); }
        }
    }

    // Schermi cambiati (risoluzione, monitor collegato o tolto, rotazione): l'overlay torna a coprire tutto lo schermo
    // virtuale, con una superficie della misura nuova (prima restava quella vecchia e il genio usciva deformato)
    void aggiornaSchermo() {
        // schermi divisi fra le schede: si rifanno le superfici delle altre schede, se qualcosa e' cambiato
        if (!secondario) {
            std::vector<Gruppo> gruppi;
            area = dividiSchermi(gruppi);
            bool uguali = gruppi.size() == altri.size();
            for (size_t i = 0; uguali && i < gruppi.size(); i++) uguali = EqualRect(&gruppi[i].r, &altri[i]->area) && gruppi[i].g.dev == altri[i]->devSua;
            // (anche se una ha gia' scelto la scheda: con un'altra frequenza o risoluzione il confronto si rifa' da capo)
            for (const auto& m : altri) if (m->scelta || m->lente) uguali = false;
            if (!uguali) { togliAltri(); creaAltri(gruppi); }
        }
        origine = {area.left, area.top};
        const int w = area.right - area.left, hh = area.bottom - area.top;
        if (ridotta && !visibile) {
            if (w > 0 && hh > 0) { W = w; H = hh; }
            return;
        }
        if ((w != W || hh != H) && sc && w > 0 && hh > 0) {
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
            if (rtv) { rtv->Release(); rtv = nullptr; }
            ctx->Flush();
            if (SUCCEEDED(sc->ResizeBuffers(0, (UINT)w, (UINT)hh, DXGI_FORMAT_UNKNOWN, 0))) { W = w; H = hh; ridotta = false; tuttoSporco = true; }
        }
        // la vista si rifa' anche a misura invariata se manca (prima, fallita una volta, il genio restava senza
        // superficie per sempre a quella risoluzione, R20261121-003154-S6)
        if (!rtv && sc) {
            ID3D11Texture2D* bb = nullptr;
            if (SUCCEEDED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb)) && bb) { if (FAILED(dev->CreateRenderTargetView(bb, nullptr, &rtv))) rtv = nullptr; bb->Release(); }
        }
        if (visibile) posizionaSopra(SWP_NOACTIVATE);
    }

    // la GPU e' stata persa (driver aggiornato o riavviato, errore della scheda video): niente si disegna piu' finche'
    // il motore non si ricrea da capo (FluidWin si riavvia da solo)
    bool perso = false;
    UINT intervallo = 1;   // Present: 1 = aspetta il vblank di DWM; 0 quando il ritmo lo da' gia' uno schermo piu' lento (ritmo.h)
    void controllaPresent(HRESULT hr) { if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) perso = true; }
    bool gpuPersa() { for (auto& m : altri) { m->pulisciCopie(&altri); if (m->gpuPersa()) perso = true; } if (riserva && riserva->gpuPersa()) perso = true; if (!perso && dev && dev->GetDeviceRemovedReason() != S_OK) perso = true; return perso; }

    // Disegna un fotogramma con tutti gli elementi e lo presenta (attende il vblank). Con piu' schede ogni superficie
    // disegna gli elementi che toccano i suoi schermi; una sola aspetta il vblank, quella dello schermo dove si anima
    // (per ultima: le altre si presentano senza attese, e se non hanno niente da cambiare non si toccano)
    void disegna(const std::vector<Elemento>& el) {
        if (altri.empty()) { disegnaQui(el); contaFotogramma(nullptr); return; }
        std::vector<Motore*> tutti{this};
        for (auto& m : altri) tutti.push_back(m.get());
        std::vector<std::vector<Elemento>> parti(tutti.size());
        for (const Elemento& e : el) {
            if (!e.img || !e.img->srv || e.alfa <= 0.0) continue;
            const RECT b = ingombro(e);
            for (size_t i = 0; i < tutti.size(); i++) {
                // (2 pixel sono il margine di ingombro: una finestra a filo del bordo non tocca lo schermo accanto)
                RECT x;
                if (!IntersectRect(&x, &b, &tutti[i]->area) || x.right - x.left <= 2 || x.bottom - x.top <= 2) continue;
                if (RECT y; !IsRectEmpty(&e.solo) && !IntersectRect(&y, &e.solo, &tutti[i]->area)) continue;
                parti[i].push_back(e);
            }
        }
        MONITORINFO mi{}; mi.cbSize = sizeof(mi);
        const bool noto = ritmoSu && GetMonitorInfoW(ritmoSu, &mi);
        const POINT centro = {(mi.rcMonitor.left + mi.rcMonitor.right) / 2, (mi.rcMonitor.top + mi.rcMonitor.bottom) / 2};
        size_t guida = tutti.size(), primo = tutti.size();
        std::vector<bool> serve(tutti.size());
        for (size_t i = 0; i < tutti.size(); i++) {
            serve[i] = !parti[i].empty() || !IsRectEmpty(&tutti[i]->zonaPrima);
            if (!serve[i]) continue;
            if (primo == tutti.size()) primo = i;
            if (noto && PtInRect(&tutti[i]->area, centro)) guida = i;
        }
        if (guida == tutti.size()) guida = primo;
        if (guida == tutti.size()) { guida = 0; serve[0] = true; }   // (niente da disegnare: l'attesa la fa il principale)
        // (solo le superfici con qualcosa da disegnare: quelle che puliscono soltanto, o la guida forzata, non costano)
        if (std::count_if(parti.begin(), parti.end(), [](const auto& p) { return !p.empty(); }) > 1) suPiuSchede++;
        const UINT attesa = intervallo;
        for (size_t giro = 0; giro < 2; giro++) for (size_t i = 0; i < tutti.size(); i++) {
            if (!serve[i] || (i == guida) != (giro == 1)) continue;
            Motore& m = *tutti[i];
            m.intervallo = i == guida ? attesa : 0;
            if (i) { m.misuraTempi = misuraTempi; m.sotto = sotto; m.ritaglio = ritaglio; m.raggioRitaglio = raggioRitaglio; m.ordina(sopraDi); m.raggioAngoli = raggioAngoli; m.prendiFoto(*this, parti[i]); m.mostra(true); }
            if (i && i == guida) m.leggiFine();
            m.disegnaQui(parti[i]);
            if (i && i == guida) m.segnaFine();
            if (m.perso) perso = true;
        }
        intervallo = attesa;
        contaFotogramma(guida ? tutti[guida] : nullptr);
        if (vecchia && --vecchiaPer <= 0) { vecchia->distruggi(); vecchia.reset(); }
        lasciaProva();
    }

    void disegnaQui(const std::vector<Elemento>& el) {
        if (perso || provaPresent == 5 || (!rtv && !ripristinaSuperficie())) return;
        const float zero[4] = {0, 0, 0, 0};
        Tempo* tempo = misuraTempi ? iniziaTempo() : nullptr;
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        ctx->ClearRenderTargetView(rtv, zero);
        D3D11_VIEWPORT vp{0, 0, (float)W, (float)H, 0, 1};
        ctx->RSSetViewports(1, &vp);
        ctx->RSSetState(rast);
        ctx->IASetInputLayout(layout);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        UINT passo = sizeof(Vertice), off = 0;
        ctx->IASetVertexBuffers(0, 1, &vbuf, &passo, &off);
        ctx->VSSetShader(vs, nullptr, 0);
        ctx->PSSetShader(ps, nullptr, 0);
        ctx->PSSetSamplers(0, 1, &camp);
        ctx->VSSetConstantBuffers(0, 1, &cbuf);
        ctx->PSSetConstantBuffers(0, 1, &cbuf);
        const float bf[4] = {0, 0, 0, 0};
        ctx->OMSetBlendState(blend, bf, 0xFFFFFFFF);
        if (!logoProvato) { logoProvato = true; creaLogo(); }   // (una volta; se non riesce la tavola resta senza logo)
        ctx->PSSetShaderResources(1, 1, &logoMaschera.srv);
        // zona disegnata in questo fotogramma (coordinate schermo), per i rettangoli sporchi del Present (vedi sotto)
        float bx0 = 1e30f, by0 = 1e30f, bx1 = -1e30f, by1 = -1e30f;
        const auto conta = [&](const Vertice& v) { bx0 = std::min(bx0, v.x); by0 = std::min(by0, v.y); bx1 = std::max(bx1, v.x); by1 = std::max(by1, v.y); };
        for (const Elemento& e : el) {
            if (!e.img || !e.img->srv || e.alfa <= 0.0) continue;
            D3D11_MAPPED_SUBRESOURCE m;
            if (SUCCEEDED(ctx->Map(cbuf, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
                Costanti* c = (Costanti*)m.pData;
                c->origine[0] = (float)origine.x; c->origine[1] = (float)origine.y;
                c->dimensione[0] = (float)W; c->dimensione[1] = (float)H;
                c->alfa = (float)e.alfa; c->raggio = e.raggio >= 0 ? (float)e.raggio : raggioAngoli;
                const bool misuraOmbra = e.ombra && e.ombraW > 0 && e.ombraH > 0;
                c->texDim[0] = misuraOmbra ? (float)e.ombraW : (float)e.img->w; c->texDim[1] = misuraOmbra ? (float)e.ombraH : (float)e.img->h;
                c->ombra = e.ombra ? 1.0f : 0.0f;
                c->pad[0] = (float)e.alza;
                c->pad[1] = (float)e.raggioY; c->pad[2] = e.bordo ? 1.0f : 0.0f;
                c->estensione[0] = (float)e.finU; c->estensione[1] = (float)e.finV;
                c->sfumaBordo[0] = (float)e.sfumaX; c->sfumaBordo[1] = (float)e.sfumaY;
                c->tinta[0] = e.tinta[0]; c->tinta[1] = e.tinta[1]; c->tinta[2] = e.tinta[2];
                c->tinta[3] = e.ombra ? 0.0f : (float)std::clamp(e.vuoto, 0.0, 1.0);
                c->logo[0] = logoMaschera.srv ? (float)e.logo : 0.0f; c->logo[1] = c->logo[2] = c->logo[3] = 0;
                ctx->Unmap(cbuf, 0);
            }
            ctx->PSSetShaderResources(0, 1, &e.img->srv);
            if (e.maglia) {
                if (e.colonne * 2 > RIGHE * 2) continue;   // il buffer dei vertici ha posto per RIGHE * 2 vertici per striscia
                const Vertice* maglia = e.bordo ? allargata(e) : e.maglia;
                for (int k = 0; k < e.righe * e.colonne; k++) conta(maglia[k]);
                // una striscia di triangoli per ogni coppia di righe della griglia
                for (int r = 0; r + 1 < e.righe; r++) {
                    if (FAILED(ctx->Map(vbuf, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) break;
                    Vertice* o = (Vertice*)m.pData;
                    for (int c = 0; c < e.colonne; c++) { o[c * 2] = maglia[r * e.colonne + c]; o[c * 2 + 1] = maglia[(r + 1) * e.colonne + c]; }
                    ctx->Unmap(vbuf, 0);
                    if (provaPresent < 2 || provaPresent > 3) ctx->Draw(e.colonne * 2, 0);
                }
                continue;
            }
            static Vertice v[RIGHE * 2];   // (la memoria mappata non si rilegge: si prepara qui, si conta, si copia)
            griglia(e, v);
            for (const Vertice& x : v) conta(x);
            if (FAILED(ctx->Map(vbuf, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) continue;
            memcpy(m.pData, v, sizeof(v));
            ctx->Unmap(vbuf, 0);
            if (provaPresent < 2 || provaPresent > 3) ctx->Draw(RIGHE * 2, 0);
        }
        if (sopraDi) togliRitaglio();
        // Rettangoli sporchi (audit sul doppio schermo, P2): la superficie e' grande quanto tutti gli schermi insieme,
        // e senza indicazioni DWM ricomponeva ogni schermo a ogni fotogramma, anche quelli dove non si muove niente (e
        // con due schede video copiava la superficie intera dall'una all'altra). Il contenuto resta intero e corretto
        // (si pulisce e si ridisegna tutto): si dice solo cosa e' cambiato, cioe' la zona di adesso piu' quella del
        // fotogramma prima (dove c'era qualcosa che ora non c'e'). Dopo un ResizeBuffers si presenta tutto
        RECT ora{};
        if (bx1 >= bx0) ora = {(LONG)std::floor(bx0) - origine.x - 2, (LONG)std::floor(by0) - origine.y - 2,
                               (LONG)std::ceil(bx1) - origine.x + 2, (LONG)std::ceil(by1) - origine.y + 2};
        RECT sporco{}; UnionRect(&sporco, &ora, &zonaPrima);
        const RECT tutta{0, 0, W, H};
        IntersectRect(&sporco, &sporco, &tutta);
        zonaPrima = ora;
        DXGI_PRESENT_PARAMETERS pp{};
        if (!tuttoSporco) {
            if (IsRectEmpty(&sporco) || provaPresent == 3) sporco = {0, 0, 1, 1};   // (niente cambiato: un pixel trasparente com'era)
            pp.DirtyRectsCount = 1; pp.pDirtyRects = &sporco;
        }
        tuttoSporco = false;
        if (tempo) { ctx->End(tempo->fine); ctx->End(tempo->orologio); tempo->inCorso = true; }
        const double t0 = ritmo::adesso();
        controllaPresent(sc->Present1(intervallo, 0, &pp));
        durataPresent = ritmo::adesso() - t0;
        if (misuraTempi) { presN++; presSomma += durataPresent; presMax = std::max(presMax, durataPresent); sporcoSomma += (double)(sporco.right - sporco.left) * (sporco.bottom - sporco.top) / ((double)W * H); }
    }
    // ---- sopra al dock ----
    // Subito sopra a questa finestra (le icone del dock) invece che sotto. Il vetro del dock e' una sfocatura dal vivo di
    // quello che ha sotto: con il genio li' sotto Windows la rifaceva a ogni fotogramma e, col mouse sul dock, su una Vega
    // 11 a 2560x1440 lo schermo scendeva a 64 aggiornamenti al secondo, con buchi da 24 ms (vetro nascosto: 141 e nessun
    // buco). Dove c'e' il vetro (ritaglio) il genio non si disegna: la finestra sembra passarci dietro come prima
    HWND sopraDi = nullptr;
    RECT ritaglio{};            // il vetro del dock (coordinate schermo)
    float raggioRitaglio = 0;
    void ordina(HWND dock) {
        if (sopraDi == dock) return;
        sopraDi = dock;
        if (visibile) posizionaSopra(SWP_NOACTIVATE);
    }
    HWND finestraPer(const RECT& r) const { for (const auto& m : altri) if (RECT x; IntersectRect(&x, &r, &m->area)) return m->finestra; return finestra; }
    void togliRitaglio() {
        RECT r = ritaglio;
        InflateRect(&r, -1, -1);   // (un punto dentro: il bordo del taglio resta sul bordo del vetro)
        ID3D11DeviceContext1* c1 = nullptr;
        if (IsRectEmpty(&r) || FAILED(ctx->QueryInterface(__uuidof(ID3D11DeviceContext1), (void**)&c1)) || !c1) return;
        OffsetRect(&r, -origine.x, -origine.y);
        // angoli tondi: una riga alla volta in alto e in basso, il resto in un pezzo
        const int g = std::clamp((int)std::lround(raggioRitaglio), 0, (int)std::min(r.right - r.left, r.bottom - r.top) / 2);
        std::vector<D3D11_RECT> pezzi;
        for (int y = 0; y < g; y++) {
            const double d = g - y - 0.5;
            const LONG x = (LONG)std::ceil(g - std::sqrt(std::max(0.0, (double)g * g - d * d)));
            if (r.left + x >= r.right - x) continue;
            pezzi.push_back({r.left + x, r.top + y, r.right - x, r.top + y + 1});
            pezzi.push_back({r.left + x, r.bottom - y - 1, r.right - x, r.bottom - y});
        }
        pezzi.push_back({r.left, r.top + g, r.right, r.bottom - g});
        const RECT tutta{0, 0, W, H};
        std::vector<D3D11_RECT> dentro;
        for (const D3D11_RECT& p : pezzi) if (RECT x; IntersectRect(&x, &p, &tutta)) dentro.push_back(x);
        const float zero[4] = {0, 0, 0, 0};
        if (!dentro.empty()) c1->ClearView(rtv, zero, dentro.data(), (UINT)dentro.size());
        c1->Release();
    }
    // (per il registro) quanto e' durato il Present piu' lungo dell'ultimo fotogramma: li' si aspetta la scheda video
    double durataPresent = 0;
    // r tocca gli schermi di una scheda sola?
    bool suUnaScheda(const RECT& r) const {
        RECT x; int n = IntersectRect(&x, &r, &area) != FALSE;
        for (const auto& m : altri) n += IntersectRect(&x, &r, &m->area) != FALSE;
        return n < 2;
    }
    bool piuSchede() const { return !altri.empty(); }
    unsigned suPiuSchede = 0;   // fotogrammi disegnati da piu' di una scheda insieme (registro: costano di piu')
    double tempoPresent() const { double d = durataPresent; for (auto& m : altri) d = std::max(d, m->durataPresent); return d; }

    // ---- tempi della scheda video (--prova-tempi con --log) ----
    // Quanto lavora davvero la scheda per un nostro fotogramma, dall'inizio della pulizia alla fine dell'ultimo disegno. Se
    // e' poco e il Present dura tanto, l'attesa e' della composizione o di un altro lavoro sulla stessa scheda
    struct Tempo { ID3D11Query *orologio = nullptr, *inizio = nullptr, *fine = nullptr; bool inCorso = false; };
    bool misuraTempi = false;
    Tempo tempi[8];
    int tempoQui = 0, gpuN = 0, presN = 0;
    double gpuSomma = 0, gpuMax = 0, presSomma = 0, presMax = 0, sporcoSomma = 0;
    void raccogliTempi() {   // (senza mai aspettare la scheda)
        for (Tempo& q : tempi) {
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT o{}; UINT64 a = 0, b = 0;
            if (!q.inCorso || ctx->GetData(q.orologio, &o, sizeof(o), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
                ctx->GetData(q.inizio, &a, sizeof(a), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK || ctx->GetData(q.fine, &b, sizeof(b), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
            q.inCorso = false;
            if (o.Disjoint || !o.Frequency || b < a) continue;
            const double d = double(b - a) / double(o.Frequency);
            gpuN++; gpuSomma += d; gpuMax = std::max(gpuMax, d);
        }
    }
    Tempo* iniziaTempo() {
        raccogliTempi();
        Tempo& q = tempi[tempoQui++ % 8];
        if (q.inCorso) return nullptr;   // (scheda indietro di otto fotogrammi: questo non si misura)
        const D3D11_QUERY_DESC dj{D3D11_QUERY_TIMESTAMP_DISJOINT, 0}, ts{D3D11_QUERY_TIMESTAMP, 0};
        if ((!q.orologio && FAILED(dev->CreateQuery(&dj, &q.orologio))) || (!q.inizio && FAILED(dev->CreateQuery(&ts, &q.inizio))) ||
            (!q.fine && FAILED(dev->CreateQuery(&ts, &q.fine)))) return nullptr;
        ctx->Begin(q.orologio); ctx->End(q.inizio);
        return &q;
    }
    void liberaTempi() { for (Tempo& q : tempi) { if (q.orologio) q.orologio->Release(); if (q.inizio) q.inizio->Release(); if (q.fine) q.fine->Release(); q = Tempo{}; } }
    void scriviTempi(const char* chi, void (*r)(const char*)) {
        if (!presN || !r) return;
        raccogliTempi();
        char b[300];
        snprintf(b, sizeof(b), "tempi: %s %dx%d, %d fotogrammi, scheda al lavoro media %.2f max %.2f ms (%d misurati), Present media %.1f max %.1f ms, zona cambiata %.0f%%", chi, W, H, presN,
                 gpuN ? gpuSomma / gpuN * 1000 : 0.0, gpuMax * 1000, gpuN, presSomma / presN * 1000, presMax * 1000, sporcoSomma / presN * 100);
        r(b);
        gpuN = presN = 0; gpuSomma = gpuMax = presSomma = presMax = sporcoSomma = 0;
    }

    // GPU e contesto del genio (le immagini vive della gelatina arrivano qui, senza passare dal processore)
    ID3D11Device* dispositivo() const { return dev; }
    ID3D11DeviceContext* contesto() const { return ctx; }

    // dst diventa una copia di src (stessa misura, stessi livelli di dettaglio), pronta a ricevere le immagini vive
    bool copia(const Immagine& src, Immagine& dst) {
        dst.libera();
        if (!src.tex) return false;
        D3D11_TEXTURE2D_DESC td{}; src.tex->GetDesc(&td);
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &dst.tex))) return false;
        ctx->CopyResource(dst.tex, src.tex);
        if (FAILED(dev->CreateShaderResourceView(dst.tex, nullptr, &dst.srv))) { dst.libera(); return false; }
        dst.w = src.w; dst.h = src.h; dst.versione = 0;
        return true;
    }

    // I pixel di una foto rimpicciolita (BGRA opaco), per chi disegna con Direct2D: il livello piu' piccolo che non scende
    // sotto 'lato' px. Le foto delle finestre ridotte hanno gia' le mipmap: si copia e si legge solo quel livello
    bool leggiPiccola(const Immagine& src, int lato, std::vector<UINT>& px, int& w, int& h) {
        if (!src.tex || !ctx || perso) return false;
        D3D11_TEXTURE2D_DESC td{}; src.tex->GetDesc(&td);
        UINT liv = 0;
        while (liv + 1 < td.MipLevels && (int)std::max(td.Width >> (liv + 1), td.Height >> (liv + 1)) >= lato) liv++;
        const UINT lw = std::max(1u, td.Width >> liv), lh = std::max(1u, td.Height >> liv);
        td.Width = lw; td.Height = lh; td.MipLevels = 1; td.ArraySize = 1; td.Usage = D3D11_USAGE_STAGING;
        td.BindFlags = 0; td.MiscFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Texture2D* st = nullptr;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &st)) || !st) return false;
        ctx->CopySubresourceRegion(st, 0, 0, 0, 0, src.tex, liv, nullptr);
        D3D11_MAPPED_SUBRESOURCE m{};
        const bool ok = SUCCEEDED(ctx->Map(st, 0, D3D11_MAP_READ, 0, &m));
        if (ok) {
            px.resize((size_t)lw * lh);
            for (UINT y = 0; y < lh; y++) memcpy(px.data() + (size_t)y * lw, (const BYTE*)m.pData + (size_t)y * m.RowPitch, (size_t)lw * 4);
            ctx->Unmap(st, 0);
            w = (int)lw; h = (int)lh;
        }
        st->Release();
        return ok;
    }

    // dopo aver cambiato il livello principale di un'immagine: si rifanno quelli piu' piccoli (rimpicciolita resta morbida)
    void rifaiMips(Immagine& i) { if (i.srv) ctx->GenerateMips(i.srv); }

    // Copia del solo livello principale in un'immagine nuova, con o senza mipmap (vedi creaImmagine). Per il contenuto
    // vivo della gelatina: senza mipmap durante il trascinamento (si disegna a grandezza naturale: rifarle a ogni
    // immagine era lavoro della GPU sprecato), con le mipmap una volta sola se poi la rimpicciolisce il genio
    bool copiaLivello0(const Immagine& src, Immagine& dst, bool conMip) {
        dst.libera();
        if (!src.tex || !creaImmagine(src.w, src.h, dst, conMip)) return false;
        ctx->CopySubresourceRegion(dst.tex, 0, 0, 0, 0, src.tex, 0, nullptr);
        std::copy(src.tinta, src.tinta + 3, dst.tinta);
        if (conMip) ctx->GenerateMips(dst.srv);
        return true;
    }

    // Pulisce l'overlay (nessun contenuto) senza nasconderlo
    void svuota() {
        if (misuraTempi && !secondario) { scriviTempi("genio principale", registro); for (auto& m : altri) m->scriviTempi("genio altra scheda", registro); }
        if (perso || (!visibile && ridotta) || (!rtv && !ripristinaSuperficie())) return;
        const float zero[4] = {0, 0, 0, 0};
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        ctx->ClearRenderTargetView(rtv, zero);
        zonaPrima = RECT{}; tuttoSporco = true;   // (presentato per intero: il prossimo fotogramma riparte da zero)
        controllaPresent(sc->Present(intervallo, 0));
        for (auto& m : altri) if (m->visibile) { m->intervallo = 0; m->svuota(); if (m->perso) perso = true; }
    }

private:
    // ---- piu' schede video (vedi altri) ----
    struct Gruppo { gpu::Condivisa g; RECT r; };                // gli schermi di una scheda
    struct Copia { ID3D11Texture2D* di; Immagine img; ID3D11Texture2D* lettura; bool attesa; unsigned inArrivo; };
    HINSTANCE istanza = nullptr;
    bool secondario = false;
    RECT area{};                       // gli schermi coperti da questa superficie (coordinate schermo)
    ID3D11Device* devSua = nullptr;    // la scheda degli schermi (dev puo' essere quella predefinita: vedi applicaScelta)
    std::list<Copia> copie;            // le foto del principale, copiate su questa scheda (tengono viva l'originale)
    // confronto fra le due schede: 0 la scheda degli schermi, 1 quella predefinita in prova, 2 deciso
    int scelta = 0, lente = 0; bool daCambiare = false; double passoSua = 0;
    // sulla scheda predefinita da quando, e dopo quanti secondi si riprova quella degli schermi (raddoppia ogni volta che
    // la predefinita rivince): la scelta era fino al cambio di schermi, e un confronto sfortunato durava ore
    double cambiataA = 0, riprovaDopo = 60;
    std::vector<double> passi;
    // quanto ci mette la scheda a finire un fotogramma: un evento dopo il Present, guardato all'inizio dei fotogrammi
    // dopo, senza mai aspettarlo. Serve dove si presenta senza attese (schermo piu' lento di quello di DWM): di solito
    // Present aspetta lo stesso se la scheda resta indietro (misurato con Radeon a 120 Hz: 54 fotogrammi disegnati e 54
    // a schermo), ma un altro driver potrebbe non farlo, e il tempo del ciclo da solo non vedrebbe la lentezza
    ID3D11Query* fine = nullptr; bool fineInCorso = false; double fineDa = 0;
    std::vector<double> fini;
    void segnaFine() {
        if (fineInCorso || scelta == 2 || !ctx) return;
        if (!fine) { D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT, 0}; if (FAILED(dev->CreateQuery(&qd, &fine))) { fine = nullptr; return; } }
        ctx->End(fine); fineInCorso = true; fineDa = ritmo::adesso();
    }
    void leggiFine() {
        if (!fineInCorso) return;
        BOOL b = FALSE;
        if (ctx->GetData(fine, &b, sizeof(b), 0) == S_FALSE) return;
        fineInCorso = false;
        if (const double d = ritmo::adesso() - fineDa; d < 0.5) fini.push_back(d);   // (oltre: overlay fermo in mezzo)
    }
    double ultimoFotogramma = -1;
    Motore* ultimaGuida = nullptr;
    double statoDa = -1, statoMax = 0; int statoN = 0;

    void scrivi(const char* f, ...) {
        if (!registro) return;
        char b[300]; va_list a; va_start(a, f); vsnprintf(b, sizeof(b), f, a); va_end(a);
        registro(b);
    }

    // Divide gli schermi fra le schede: torna la zona di questa (il principale), in gruppi le altre. Tutto lo schermo
    // virtuale e nessun gruppo (come con una scheda sola) se la scheda predefinita non ha schermi, se uno schermo non si
    // trova, o se gli schermi sono alternati (la zona di una scheda coprirebbe quelli di un'altra)
    RECT dividiSchermi(std::vector<Gruppo>& gruppi) {
        gruppi.clear();
        const LONG vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
        const RECT tutto = {vx, vy, vx + GetSystemMetrics(SM_CXVIRTUALSCREEN), vy + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
        if (unaSola || !gpu::condivisa().dev) return tutto;
        struct S { ID3D11Device* d; RECT r; };
        std::vector<S> schermi;
        std::vector<Gruppo> g;
        IDXGIFactory1* f = nullptr; IDXGIAdapter1* ad = nullptr;
        if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&f))) return tutto;
        for (UINT i = 0; f->EnumAdapters1(i, &ad) != DXGI_ERROR_NOT_FOUND; i++) {
            DXGI_ADAPTER_DESC1 ds{}; ad->GetDesc1(&ds);
            IDXGIOutput* o = nullptr;
            for (UINT j = 0; !(ds.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && ad->EnumOutputs(j, &o) != DXGI_ERROR_NOT_FOUND; j++) {
                DXGI_OUTPUT_DESC d{};
                if (SUCCEEDED(o->GetDesc(&d)) && d.AttachedToDesktop) {
                    // (copie della stessa scheda: quella condivisa; con --prova-superfici una device a parte per ogni schermo
                    // che non comincia in 0,0, per provare piu' superfici su un PC con una scheda sola)
                    const bool finta = provaSuperfici && (d.DesktopCoordinates.left || d.DesktopCoordinates.top);
                    const gpu::Condivisa c = gpu::per(ds.AdapterLuid, finta ? 2 : 0);
                    schermi.push_back({c.dev, d.DesktopCoordinates});
                    bool gia = false;
                    for (auto& x : g) if (x.g.dev == c.dev) { UnionRect(&x.r, &x.r, &d.DesktopCoordinates); gia = true; }
                    if (!gia) g.push_back({c, d.DesktopCoordinates});
                }
                o->Release();
            }
            ad->Release();
        }
        f->Release();
        RECT mia{}; bool trovata = false;
        for (const auto& x : g) if (x.g.dev == gpu::condivisa().dev) { mia = x.r; trovata = true; }
        if (!trovata || g.size() < 2 || (int)schermi.size() != GetSystemMetrics(SM_CMONITORS)) return tutto;
        for (const auto& x : g) for (const auto& s : schermi)
            if (RECT r; s.d != x.g.dev && IntersectRect(&r, &x.r, &s.r)) { scrivi("genio: schermi alternati fra le schede, una superficie sola"); return tutto; }
        for (const auto& x : g) if (x.g.dev != gpu::condivisa().dev) gruppi.push_back(x);
        return mia;
    }

    void creaAltri(const std::vector<Gruppo>& gruppi) {
        for (const Gruppo& x : gruppi) {
            auto m = std::make_unique<Motore>();
            m->raggioAngoli = raggioAngoli; m->registro = registro;
            if (!m->inizializza(istanza, &x.g, &x.r)) {
                // non riuscita: si torna alla superficie unica di prima, per tutti
                m->distruggi(); togliAltri(); unaSola = true;
                scrivi("genio: superficie sull'altra scheda non riuscita, una sola per tutti gli schermi");
                aggiornaSchermo();
                return;
            }
            m->devSua = x.g.dev;
            scrivi("genio: superficie sua per gli schermi %ld,%ld-%ld,%ld (altra scheda)", x.r.left, x.r.top, x.r.right, x.r.bottom);
            altri.push_back(std::move(m));
        }
    }
    void togliVecchia() { if (vecchia) { vecchia->distruggi(); vecchia.reset(); } }
    void togliAltri() { togliVecchia(); for (auto& m : altri) m->distruggi(); altri.clear(); ultimaGuida = nullptr; }

    // Un fotogramma a vuoto appena creata la superficie (la finestra e' 1x1 fuori schermo): shader del driver, logo e
    // buffer si preparano qui e non alla prima animazione. Con due schede la prima finestra aperta dopo l'avvio aveva un
    // passo da 73 ms, le successive 8-19
    void scalda() {
        const double t0 = ritmo::adesso();
        Immagine i;
        if (!creaImmagine(8, 8, i)) return;
        const RECT r = {area.left, area.top, area.left + 8, area.top + 8};
        const UINT attesa = intervallo;
        intervallo = 0;
        disegnaQui({Elemento{&i, r, r, 0, 1.0}});
        if (rtv) {   // di nuovo vuota, come dopo ogni animazione
            const float zero[4] = {0, 0, 0, 0};
            ctx->ClearRenderTargetView(rtv, zero);
            zonaPrima = RECT{}; tuttoSporco = true;
            controllaPresent(sc->Present(0, 0));
        }
        ID3D11ShaderResourceView* n = nullptr; ctx->PSSetShaderResources(0, 1, &n);
        intervallo = attesa;
        i.libera();
        SetTimer(finestra, 1, 15000, nullptr);   // (poi si riduce, come a riposo)
        scrivi("genio: superficie %ldx%ld preparata in %.1f ms", (long)W, (long)H, (ritmo::adesso() - t0) * 1000);
    }

    template <class T> static void via(T*& p) { if (p) { p->Release(); p = nullptr; } }
    // solo per le superfici delle altre schede: il principale vive quanto FluidWin
    void distruggi() {
        if (riserva) { riserva->distruggi(); riserva.reset(); }
        liberaTempi();
        liberaCopie(); logoMaschera.libera(); logoProvato = false;
        via(fine); fineInCorso = false; fini.clear(); passi.clear();
        if (ctx) { ctx->OMSetRenderTargets(0, nullptr, nullptr); ID3D11ShaderResourceView* n[2]{}; ctx->PSSetShaderResources(0, 2, n); }
        via(rtv); via(vs); via(ps); via(layout); via(vbuf); via(cbuf); via(camp); via(blend); via(rast);
        via(visual); via(target); via(dcomp); via(sc);
        if (finestra) { SetWindowLongPtrW(finestra, GWLP_USERDATA, 0); DestroyWindow(finestra); finestra = nullptr; }
        if (ctx) ctx->Flush();
        via(ctx); via(dev);
        visibile = ridotta = false; zonaPrima = RECT{}; tuttoSporco = true;
    }

    // copie di foto che nessuno usa piu' (resta solo il nostro riferimento all'originale): un clic sulla barra di una
    // finestra la fotografa anche se poi non la si trascina, e l'overlay non si apre ne' si chiude
    // tutte: le superfici secondarie, per contare i riferimenti all'originale tenuti dalle copie di tutte (senza: solo
    // il nostro). Prima contava sempre solo questa: con tre schede due copie della stessa foto si tenevano
    // in vita a vicenda (Codex R20261212-151427-S1)
    void pulisciCopie(const std::vector<std::unique_ptr<Motore>>* tutte = nullptr) {
        for (auto it = copie.begin(); it != copie.end();) {
            ULONG nostri = 0;
            if (tutte) { for (const auto& n : *tutte) for (const Copia& c : n->copie) if (c.di == it->di) nostri++; }
            else nostri = 1;
            it->di->AddRef();
            if (it->di->Release() > nostri) { ++it; continue; }
            it->img.libera(); via(it->lettura); via(it->di); it = copie.erase(it);
        }
    }
    void liberaCopie() { for (Copia& c : copie) { c.img.libera(); via(c.lettura); via(c.di); } copie.clear(); }

    // La maglia con i vertici del contorno spostati 1,5 pixel in fuori (uv in proporzione, oltre 0..1): da' allo shader
    // i pixel su cui sfumare i lati
    const Vertice* allargata(const Elemento& e) {
        const int C = e.colonne, R = e.righe;
        magliaLarga.assign(e.maglia, e.maglia + C * R);
        if (C < 2 || R < 2) return magliaLarga.data();
        const auto fuori = [](Vertice& a, const Vertice& b) {
            const float dx = a.x - b.x, dy = a.y - b.y, l = std::hypot(dx, dy);
            if (l < 1.0f) return;
            const float k = 1.5f / l;
            a = {a.x + dx * k, a.y + dy * k, a.u + (a.u - b.u) * k, a.v + (a.v - b.v) * k};
        };
        Vertice* m = magliaLarga.data();
        for (int r = 0; r < R; r++) { fuori(m[r * C], m[r * C + 1]); fuori(m[r * C + C - 1], m[r * C + C - 2]); }
        for (int c = 0; c < C; c++) { fuori(m[c], m[C + c]); fuori(m[(R - 1) * C + c], m[(R - 2) * C + c]); }
        return m;
    }
    std::vector<Vertice> magliaLarga;

    // rettangolo a schermo di un elemento (con un margine: l'ombra ha gia' il suo nella griglia)
    static RECT ingombro(const Elemento& e) {
        RECT r;
        if (e.maglia) {
            float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
            for (int k = 0; k < e.righe * e.colonne; k++) {
                x0 = std::min(x0, e.maglia[k].x); x1 = std::max(x1, e.maglia[k].x);
                y0 = std::min(y0, e.maglia[k].y); y1 = std::max(y1, e.maglia[k].y);
            }
            if (x1 < x0) return RECT{};
            r = {(LONG)std::floor(x0), (LONG)std::floor(y0), (LONG)std::ceil(x1), (LONG)std::ceil(y1)};
        } else {
            static Vertice v[RIGHE * 2];
            griglia(e, v);
            float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
            for (const Vertice& p : v) { x0 = std::min(x0, p.x); x1 = std::max(x1, p.x); y0 = std::min(y0, p.y); y1 = std::max(y1, p.y); }
            r = {(LONG)std::floor(x0), (LONG)std::floor(y0), (LONG)std::ceil(x1), (LONG)std::ceil(y1)};
        }
        InflateRect(&r, 2, 2);
        return r;
    }

    Immagine* copiaDaPixel(const Immagine& src, const void* px, bool conMip, UINT passo = 0) {
        pulisciCopie();
        copie.push_back({src.tex, {}, nullptr, false, src.versione});
        Copia& c = copie.back();
        if (!creaImmagine(src.w, src.h, c.img, conMip)) { copie.pop_back(); return nullptr; }
        src.tex->AddRef();
        c.img.versione = src.versione; std::copy(src.tinta, src.tinta + 3, c.img.tinta);
        ctx->UpdateSubresource(c.img.tex, 0, nullptr, px, passo ? passo : src.w * 4, 0);
        if (conMip) ctx->GenerateMips(c.img.srv);
        return &c.img;
    }

    static ID3D11Texture2D* perLettura(ID3D11Device* d, ID3D11Texture2D* t) {
        D3D11_TEXTURE2D_DESC td{}; t->GetDesc(&td);
        td.MipLevels = 1; td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.MiscFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Texture2D* o = nullptr;
        return SUCCEEDED(d->CreateTexture2D(&td, nullptr, &o)) ? o : nullptr;
    }

    // Gli elementi con le foto di questa scheda. Una foto mai vista si copia subito passando dal processore (una volta
    // sola: di solito c'e' gia' da carica()). Se i pixel cambiano (contenuto vivo) la copia si aggiorna senza aspettare
    // la GPU: il movimento resta fluido, il contenuto arriva uno o due fotogrammi dopo
    void prendiFoto(Motore& p, std::vector<Elemento>& el) {
        if (p.dev == dev) return;
        for (size_t i = 0; i < el.size();) {
            const Immagine* img = fotoMia(p, *el[i].img);
            if (!img) { el.erase(el.begin() + i); continue; }
            el[i].img = img; i++;
        }
    }
    const Immagine* fotoMia(Motore& p, const Immagine& src) {
        Copia* c = nullptr;
        for (Copia& x : copie) if (x.di == src.tex) { c = &x; break; }
        D3D11_TEXTURE2D_DESC td{}; src.tex->GetDesc(&td);
        D3D11_MAPPED_SUBRESOURCE m;
        if (!c) {
            ID3D11Texture2D* l = perLettura(p.dev, src.tex);
            if (!l) return nullptr;
            const double t0 = ritmo::adesso();
            p.ctx->CopySubresourceRegion(l, 0, 0, 0, 0, src.tex, 0, nullptr);
            Immagine* r = nullptr;
            if (SUCCEEDED(p.ctx->Map(l, 0, D3D11_MAP_READ, 0, &m))) { r = copiaDaPixel(src, m.pData, td.MipLevels != 1, m.RowPitch); p.ctx->Unmap(l, 0); }
            l->Release();
            p.scrivi("genio: foto %dx%d passata all'altra scheda in %.1f ms", src.w, src.h, (ritmo::adesso() - t0) * 1000);
            return r;
        }
        if (c->attesa) {
            const HRESULT hr = p.ctx->Map(c->lettura, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
            if (SUCCEEDED(hr)) {
                ctx->UpdateSubresource(c->img.tex, 0, nullptr, m.pData, m.RowPitch, 0);
                p.ctx->Unmap(c->lettura, 0);
                if (td.MipLevels != 1) ctx->GenerateMips(c->img.srv);
                c->img.versione = c->inArrivo; c->attesa = false;
            } else if (hr != DXGI_ERROR_WAS_STILL_DRAWING) c->attesa = false;
        }
        if (!c->attesa && c->img.versione != src.versione) {
            if (!c->lettura) c->lettura = perLettura(p.dev, src.tex);
            if (c->lettura) { p.ctx->CopySubresourceRegion(c->lettura, 0, 0, 0, 0, src.tex, 0, nullptr); c->attesa = true; c->inArrivo = src.versione; }
        }
        return &c->img;
    }

    // Dopo ogni fotogramma: ritmo nel registro (una riga al secondo) e, per la superficie m di un'altra scheda, la prova
    // che disegnare li' convenga davvero. Non e' sempre cosi': su un portatile Intel + NVIDIA senza MUX il dock sulla
    // NVIDIA andava a 26 fotogrammi su 75 (forse per un limite nel pannello NVIDIA, voce 294). Due gruppi di fotogrammi lenti: alla fine
    // dell'animazione si prova la scheda predefinita, e resta la migliore delle due
    void contaFotogramma(Motore* m) {
        const double t = ritmo::adesso(), dt = t - ultimoFotogramma;
        const bool continuo = ultimoFotogramma > 0 && dt < 0.15 && m == ultimaGuida;
        ultimoFotogramma = t; ultimaGuida = m;
        if (!continuo) { statoDa = t; statoN = 0; statoMax = 0; if (m) { m->passi.clear(); m->fini.clear(); } return; }
        statoN++; statoMax = std::max(statoMax, dt);
        if (t - statoDa >= 1.0) {
            scrivi("genio: %.0f fotogrammi/s, il piu' lungo %.1f ms (%s)", statoN / (t - statoDa), statoMax * 1000, m ? (m->dev == dev ? "altri schermi, scheda predefinita" : "altra scheda") : "scheda predefinita");
            statoDa = t; statoN = 0; statoMax = 0;
        }
        if (!m || m->scelta == 2 || m->daCambiare) return;
        // dock o anteprima in movimento: il tempo del fotogramma e' anche loro e non dice niente sulla scheda (sul PC con
        // due schede il confronto fatto in quel momento aveva scelto quella sbagliata)
        if (t < disturboFino) { m->fini.clear(); return; }
        m->passi.push_back(dt);
        if (m->passi.size() < 60) return;
        std::nth_element(m->passi.begin() + 10, m->passi.begin() + 35, m->passi.end());   // (i primi dieci: avvio)
        // in pari, l'evento si trova finito al secondo inizio di fotogramma: meta' del suo tempo si confronta col passo
        double passo = m->passi[35];
        if (m->fini.size() >= 10) {
            std::nth_element(m->fini.begin(), m->fini.begin() + m->fini.size() / 2, m->fini.end());
            passo = std::max(passo, m->fini[m->fini.size() / 2] / 2);
        }
        const double per = std::max(ritmo::periodo(ritmoSu), ritmo::periodoDwm());
        m->passi.clear(); m->fini.clear();
        if (m->scelta == 0) {
            // (soglia alta apposta: con la scheda solo occupata da altro, 1.3 faceva partire la prova per niente, e la
            // prova su quella sbagliata e' un trascinamento intero a 50 fotogrammi invece di 115)
            if (!provaScheda && (per <= 0 || passo < per * 1.6)) { m->lente = 0; return; }
            if (++m->lente < 2) return;
            m->passoSua = passo; m->daCambiare = true;
            scrivi("genio: %.1f ms a fotogramma sulla scheda degli schermi, si prova quella predefinita", passo * 1000);
        } else {
            // (non nettamente meglio: si torna alla scheda degli schermi. Intel + NVIDIA senza MUX: 13 ms contro 38)
            m->daCambiare = passo >= m->passoSua * 0.8;
            m->scelta = 2;
            if (!m->daCambiare) m->riprovaDopo = std::min(m->riprovaDopo * 2, 3600.0);
            scrivi("genio: scheda predefinita %.1f ms, quella degli schermi %.1f ms: resta la %s", passo * 1000, m->passoSua * 1000, m->daCambiare ? "seconda" : "prima");
        }
    }
    // Durante la prova della scheda predefinita la superficie sulla scheda degli schermi resta pronta, nascosta: persa la
    // prova si torna a lei con uno scambio, a overlay acceso. Prima si aspettava che l'overlay si nascondesse, e il resto
    // del trascinamento andava sulla scheda sbagliata (visti 17 s a 42-68 fotogrammi al secondo); creandola in quel momento
    // la finestra restava ferma 94-129 ms. Quella della prova resta a schermo finche' l'altra non ha disegnato
    std::unique_ptr<Motore> riserva;
    std::unique_ptr<Motore> vecchia; int vecchiaPer = 0;
    std::unique_ptr<Motore> scambia(std::unique_ptr<Motore>& m) {
        std::unique_ptr<Motore> n = std::move(m->riserva), v = std::move(m);
        n->scelta = v->scelta; n->passoSua = v->passoSua; n->cambiataA = v->cambiataA; n->riprovaDopo = v->riprovaDopo;
        n->daCambiare = false; n->lente = 0; n->passi.clear(); n->fini.clear();
        m = std::move(n);
        ultimaGuida = nullptr;
        return v;
    }
    void lasciaProva() {
        if (vecchia || perso) return;
        for (auto& m : altri) {
            if (!m->daCambiare || m->scelta != 2 || !m->riserva) continue;
            const double t0 = ritmo::adesso();
            vecchia = scambia(m); vecchiaPer = 2;
            scrivi("genio: tornati subito alla scheda degli schermi (%.1f ms)", (ritmo::adesso() - t0) * 1000);
            return;
        }
    }
    // a overlay nascosto: cambio di scheda deciso da contaFotogramma
    void applicaScelta() {
        for (auto& m : altri) {
            // prova finita e vinta dalla predefinita: l'altra superficie non serve piu'
            if (m->scelta == 2 && !m->daCambiare && m->riserva) { m->riserva->distruggi(); m->riserva.reset(); }
            // sulla predefinita da un po' (scelta, o prova mai finita perche' i trascinamenti erano corti): si torna a
            // quella degli schermi e il confronto ricomincia da capo
            if (!m->daCambiare && m->scelta && m->dev != m->devSua && ritmo::adesso() - m->cambiataA > m->riprovaDopo) {
                m->daCambiare = true; m->scelta = 3;
                scrivi("genio: si riprova la scheda degli schermi");
            }
            if (!m->daCambiare) continue;
            m->daCambiare = false;
            const RECT r = m->area;
            if (m->scelta == 0) {
                auto n = std::make_unique<Motore>();
                n->raggioAngoli = raggioAngoli; n->registro = registro; n->devSua = m->devSua;
                const gpu::Condivisa g = gpu::condivisa();
                if (!n->inizializza(istanza, &g, &r)) {   // (resta tutto sulla scheda degli schermi)
                    n->distruggi(); m->scelta = 2;
                    scrivi("genio: prova della scheda predefinita non riuscita, resta quella degli schermi");
                    continue;
                }
                n->scelta = 1; n->passoSua = m->passoSua; n->riprovaDopo = m->riprovaDopo; n->cambiataA = ritmo::adesso();
                n->riserva = std::move(m);
                m = std::move(n);
                ultimaGuida = nullptr;
                continue;
            }
            if (m->scelta == 3) { m->scelta = 0; m->lente = 0; }
            if (m->riserva) { scambia(m)->distruggi(); continue; }
            gpu::Condivisa g = gpu::condivisa();
            g.dev = m->devSua; g.ctx = nullptr; m->devSua->GetImmediateContext(&g.ctx);
            m->distruggi();
            const bool ok = m->inizializza(istanza, &g, &r);
            if (g.ctx) g.ctx->Release();
            if (!ok) { perso = true; scrivi("genio: cambio di scheda non riuscito"); return; }
        }
    }

    bool ridotta = false;
    RECT zonaPrima{};          // zona disegnata nel fotogramma prima (coordinate della superficie)
    bool tuttoSporco = true;   // il prossimo Present e' per intero (superficie nuova o ridimensionata)
    Immagine logoMaschera;      // logo di FluidWin per la tavola della gelatina (bianco su trasparente, con mipmap)
    bool logoProvato = false;

    // Percorso SVG con soli comandi assoluti M L A C Z (quelli di icona.svg) -> figura di Direct2D
    static void percorsoSvg(ID2D1GeometrySink* s, const char* p) {
        auto num = [&p]() { while (*p == ' ' || *p == ',') p++; char* f = nullptr; const float v = std::strtof(p, &f); p = f; return v; };
        bool aperta = false;
        while (*p) {
            while (*p == ' ') p++;
            const char c = *p ? *p++ : 0;
            if (c == 'M') { const float x = num(), y = num(); if (aperta) s->EndFigure(D2D1_FIGURE_END_CLOSED); s->BeginFigure({x, y}, D2D1_FIGURE_BEGIN_FILLED); aperta = true; }
            else if (c == 'L') { const float x = num(), y = num(); s->AddLine({x, y}); }
            else if (c == 'A') {
                const float rx = num(), ry = num(), rot = num(), grande = num(), verso = num(), x = num(), y = num();
                s->AddArc({{x, y}, {rx, ry}, rot, verso != 0 ? D2D1_SWEEP_DIRECTION_CLOCKWISE : D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE,
                           grande != 0 ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL});
            }
            else if (c == 'C') { const float a = num(), b = num(), cc = num(), d = num(), e = num(), f = num(); s->AddBezier({{a, b}, {cc, d}, {e, f}}); }
            else if (c == 'Z') { if (aperta) s->EndFigure(D2D1_FIGURE_END_CLOSED); aperta = false; }
            else if (!c) break;
        }
        if (aperta) s->EndFigure(D2D1_FIGURE_END_CLOSED);
    }

    // Il logo di FluidWin (le quattro forme bianche di icona.svg, senza il quadrato blu) disegnato una volta da
    // Direct2D in una maschera 256x256 sul processore, poi caricato con le mipmap (la tavola lo mostra a 40-150 px)
    void creaLogo() {
        const int L = 256;
        IWICImagingFactory* wic = nullptr;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) || !wic) return;
        IWICBitmap* bmp = nullptr; ID2D1RenderTarget* rt = nullptr; ID2D1PathGeometry* geo = nullptr; ID2D1SolidColorBrush* pen = nullptr;
        std::vector<UINT> px((size_t)L * L, 0);
        bool ok = SUCCEEDED(wic->CreateBitmap(L, L, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bmp)) && bmp &&
                  SUCCEEDED(fabbriche::d2d()->CreateWicBitmapRenderTarget(bmp, D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &rt)) && rt &&
                  SUCCEEDED(fabbriche::d2d()->CreatePathGeometry(&geo)) && geo &&
                  SUCCEEDED(rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &pen)) && pen;
        if (ok) {
            ID2D1GeometrySink* s = nullptr;
            ok = SUCCEEDED(geo->Open(&s)) && s;
            if (ok) {
                s->SetFillMode(D2D1_FILL_MODE_WINDING);
                percorsoSvg(s, "M 59 50 L 74 50 A 7 7 0 0 1 81 57 A 6 6 0 0 0 87 63 L 108 63 A 8 8 0 0 1 116 71 L 116 96 A 8 8 0 0 1 108 104 L 72 104 A 8 8 0 0 1 64 96 L 64 87 A 6 6 0 0 0 58 81 L 59 81 A 7 7 0 0 1 52 74 L 52 57 A 7 7 0 0 1 59 50 Z");
                percorsoSvg(s, "M 118 56 A 3 3 0 0 1 118 50 L 210 50 A 3 3 0 0 1 210 56 A 7 7 0 0 0 203 63 L 203 90 A 14 14 0 0 1 189 104 L 139 104 A 14 14 0 0 1 125 90 L 125 63 A 7 7 0 0 0 118 56 Z");
                percorsoSvg(s, "M 122 112 L 152 112 A 8 8 0 0 1 160 120 L 160 126 C 160 150 180 162 204 162 L 208 162 A 8 8 0 0 1 216 170 L 216 214 A 8 8 0 0 1 208 222 L 184 222 A 8 8 0 0 1 176 214 L 176 200 C 176 180 160 170 136 170 L 122 170 A 8 8 0 0 1 114 162 L 114 120 A 8 8 0 0 1 122 112 Z");
                ok = SUCCEEDED(s->Close());
                s->Release();
            }
        }
        if (ok) {
            // forme dell'SVG (gruppo spostato di -6,-8) tra x 46..210 e y 42..214: centrate nella maschera, con un
            // margine di 8 pixel (le mipmap non mangiano i bordi)
            const float sc = (L - 16) / 172.0f;
            rt->BeginDraw();
            rt->Clear(D2D1::ColorF(0, 0, 0, 0));
            rt->SetTransform(D2D1::Matrix3x2F::Translation(-6 - 128, -8 - 128) * D2D1::Matrix3x2F::Scale(sc, sc) * D2D1::Matrix3x2F::Translation(L / 2.0f, L / 2.0f));
            rt->FillGeometry(geo, pen);
            rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(62, 112, 106, 204), 12, 12), pen);   // il dock
            ok = SUCCEEDED(rt->EndDraw()) && SUCCEEDED(bmp->CopyPixels(nullptr, L * 4, (UINT)(px.size() * 4), (BYTE*)px.data()));
        }
        if (pen) pen->Release();
        if (geo) geo->Release();
        if (rt) rt->Release();
        if (bmp) bmp->Release();
        wic->Release();
        if (!ok || !creaImmagine(L, L, logoMaschera, true)) { logoMaschera.libera(); return; }
        ctx->UpdateSubresource(logoMaschera.tex, 0, nullptr, px.data(), L * 4, 0);
        ctx->GenerateMips(logoMaschera.srv);
    }

    void posizionaSopra(UINT bandiere) {
        if (sotto && !IsWindow(sotto)) sotto = nullptr;
        if (sopraDi && IsWindow(sopraDi)) {   // (dietro a chi le sta subito sopra: notch e anteprime restano dove sono)
            HWND prima = GetWindow(sopraDi, GW_HWNDPREV);
            if (prima == finestra) prima = GetWindow(finestra, GW_HWNDPREV);
            if (SetWindowPos(finestra, prima ? prima : HWND_TOPMOST, origine.x, origine.y, W, H, bandiere)) return;
        }
        if (!SetWindowPos(finestra, sotto ? sotto : HWND_TOPMOST, origine.x, origine.y, W, H, bandiere) && sotto) {
            sotto = nullptr;
            SetWindowPos(finestra, HWND_TOPMOST, origine.x, origine.y, W, H, bandiere);
        }
    }

    void riduciSuperficieRiposo() {
        if (visibile || ridotta || !sc || !ctx || perso) return;
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        if (rtv) { rtv->Release(); rtv = nullptr; }
        ctx->Flush();
        if (SUCCEEDED(sc->ResizeBuffers(0, 64, 64, DXGI_FORMAT_UNKNOWN, 0))) { ridotta = true; tuttoSporco = true; }
        else ripristinaSuperficie();
        if (!secondario) return;
        // Direct3D libera davvero buffer e foto solo al lavoro successivo. Sulla scheda principale ce n'e' sempre (il
        // dock); su questa, ferma, la memoria restava occupata fino all'animazione dopo
        ctx->Flush();
        IDXGIDevice3* d3 = nullptr;
        if (SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice3), (void**)&d3)) && d3) { d3->Trim(); d3->Release(); }
    }

    bool ripristinaSuperficie() {
        if (!sc || !dev || !ctx || perso || W <= 0 || H <= 0) return false;
        if (!ridotta && rtv) return true;
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        if (rtv) { rtv->Release(); rtv = nullptr; }
        ctx->Flush();
        const HRESULT hr = sc->ResizeBuffers(0, (UINT)W, (UINT)H, DXGI_FORMAT_UNKNOWN, 0);
        controllaPresent(hr);
        if (FAILED(hr)) return false;
        ridotta = false; tuttoSporco = true;
        ID3D11Texture2D* bb = nullptr;
        if (SUCCEEDED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb)) && bb) {
            if (FAILED(dev->CreateRenderTargetView(bb, nullptr, &rtv))) rtv = nullptr;
            bb->Release();
        }
        return rtv != nullptr;
    }

    static double morbido(double x) { x = std::clamp(x, 0.0, 1.0); return x * x * (3.0 - 2.0 * x); }

    // La curva del genio. Due movimenti che si sovrappongono:
    //  - i lati si piegano verso l'icona, di piu' quanto piu' la riga e' vicina alla barra
    //  - la finestra scivola verso la barra; le righe che la raggiungono si schiacciano nell'icona
    // Si calcola sempre con la barra in basso: col dock in alto o ai lati (e.lato) finestra e icona passano prima in un
    // sistema girato in cui il dock e' in basso (canonico), e i vertici tornano indietro; u e v seguono la foto vera
    static void griglia(const Elemento& e, Vertice* out) {
        const int lato = std::clamp(e.lato, 0, 3);
        const RECT fc = rettCanonico(lato, e.finestra), icc = rettCanonico(lato, e.icona);   // (vedi canonico)
        const double L = fc.left, T = fc.top, R = fc.right, B = fc.bottom;
        // la "bocca" e' meta' dell'icona: la finestra si stringe piu' a punta prima di entrarci
        const double ic = (icc.left + icc.right) / 2.0, mezza = (icc.right - icc.left) * 0.25;
        const double il = ic - mezza, ir = ic + mezza;
        double ty = icc.top;
        if (ty < B + 1) ty = B + 1;                         // la finestra tocca gia' la barra: la "bocca" e' appena sotto
        const double piega = morbido(e.p / 0.45);           // i lati si curvano
        const double scivola = morbido((e.p - 0.22) / 0.78); // poi la finestra scende nella barra
        const double D = ty - T;
        for (int k = 0; k < RIGHE; k++) {
            const double v = (double)k / (RIGHE - 1);
            const double y0 = T + v * (B - T);
            const double y = std::min(y0 + scivola * D, ty);
            const double f = morbido((y - T) / std::max(1.0, D));   // 0 in alto, 1 alla barra
            const double s = f * piega;
            const double xl = L + (il - L) * s, xr = R + (ir - R) * s;
            const P2 pl = dalCanonico(lato, xl, y), pr = dalCanonico(lato, xr, y);
            float ul, vl, ur, vr;   // (u e v della foto vera: vedi uvDalCanonico)
            uvDalCanonico(lato, 0.0f, (float)v, ul, vl); uvDalCanonico(lato, 1.0f, (float)v, ur, vr);
            out[k * 2 + 0] = {(float)pl.x, (float)pl.y, ul, vl};
            out[k * 2 + 1] = {(float)pr.x, (float)pr.y, ur, vr};
        }
    }

    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    IDXGISwapChain1* sc = nullptr;
    IDCompositionDevice* dcomp = nullptr;
    IDCompositionTarget* target = nullptr;
    IDCompositionVisual* visual = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    ID3D11InputLayout* layout = nullptr;
    ID3D11Buffer* vbuf = nullptr;
    ID3D11Buffer* cbuf = nullptr;
    ID3D11SamplerState* camp = nullptr;
    ID3D11BlendState* blend = nullptr;
    ID3D11RasterizerState* rast = nullptr;
};

} // namespace genio
