// Il motore Direct3D condiviso: una sola "device" per dock (con i suoi pannelli e il launcher), genio, gelatina e
// contenuto vivo. Ogni device avvia ~20 thread del driver video e la sua memoria: prima dock e genio ne avevano una a
// testa. Tutti la usano dal thread principale; il contenuto vivo (Windows.Graphics.Capture) anche dai suoi thread,
// per questo e' protetta per l'uso da piu' thread (ID3D10Multithread). L'onda della ricerca resta a parte: disegna in
// un thread suo mentre Direct2D del dock disegna su questa, e i due si pesterebbero lo stato della pipeline.
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <d3d10.h>
#include <dxgi1_3.h>
#include <vector>
#ifdef FLUIDWIN_D3D_DEBUG
#include <cstdio>
#include <map>
#include <string>
#include <vector>
#endif

namespace gpu {

struct Condivisa { ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr; };

inline bool predefinita = false;   // --gpu-predefinita: sempre la scheda che sceglie Windows, come prima (per confrontare)

// stesso modello di scheda (gli schermi virtuali e USB compaiono come copie della scheda vera con un LUID loro)
inline bool stessaScheda(IDXGIAdapter1* a, IDXGIAdapter1* b) {
    DXGI_ADAPTER_DESC1 x{}, y{};
    return a && b && SUCCEEDED(a->GetDesc1(&x)) && SUCCEEDED(b->GetDesc1(&y)) && x.VendorId == y.VendorId && x.DeviceId == y.DeviceId && x.SubSysId == y.SubSysId && x.Revision == y.Revision;
}

// La scheda dello schermo del portatile, se e' acceso (da rilasciare; nullptr: non e' un portatile, o e' chiuso).
// Windows da' come predefinita la scheda dello schermo principale: con il monitor esterno principale, collegato alla
// NVIDIA, il dock andava a 27 fotogrammi al secondo, sulla Intel a 75 e 165. La causa era il limite di fotogrammi a 60
// messo nel pannello NVIDIA: senza, anche la NVIDIA fa 75 sull'esterno (voce 294). La Intel resta la scelta perche' quel
// limite non la tocca
inline IDXGIAdapter1* schedaPortatile() {
    UINT32 np = 0, nm = 0;
    std::vector<DISPLAYCONFIG_PATH_INFO> p;
    std::vector<DISPLAYCONFIG_MODE_INFO> m;
    LONG r = ERROR_INSUFFICIENT_BUFFER;
    for (int prova = 0; prova < 4 && r == ERROR_INSUFFICIENT_BUFFER; prova++) {   // (gli schermi possono cambiare fra le due chiamate)
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS) return nullptr;
        p.assign(np, {}); m.assign(nm, {});
        r = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, p.data(), &nm, m.data(), nullptr);
    }
    if (r != ERROR_SUCCESS) return nullptr;
    IDXGIAdapter1* trovata = nullptr;
    for (UINT32 i = 0; i < np && !trovata; i++) {
        const auto t = p[i].targetInfo.outputTechnology;
        if (t != DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INTERNAL && t != DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EMBEDDED &&
            t != DISPLAYCONFIG_OUTPUT_TECHNOLOGY_UDI_EMBEDDED && t != DISPLAYCONFIG_OUTPUT_TECHNOLOGY_LVDS) continue;
        const LUID l = p[i].targetInfo.adapterId;
        IDXGIFactory1* f = nullptr; IDXGIAdapter1* ad = nullptr;
        if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&f))) return nullptr;
        for (UINT j = 0; !trovata && f->EnumAdapters1(j, &ad) != DXGI_ERROR_NOT_FOUND; j++) {
            DXGI_ADAPTER_DESC1 d{};
            if (SUCCEEDED(ad->GetDesc1(&d)) && d.AdapterLuid.LowPart == l.LowPart && d.AdapterLuid.HighPart == l.HighPart && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) trovata = ad;
            else ad->Release();
        }
        f->Release();
    }
    return trovata;
}

// La scheda su cui disegnare quando non e' quella predefinita (da rilasciare); nullptr: va bene la predefinita
inline IDXGIAdapter1* schedaScelta() {
    if (predefinita) return nullptr;
    IDXGIAdapter1* a = schedaPortatile();
    if (!a) return nullptr;
    IDXGIFactory1* f = nullptr; IDXGIAdapter1* prima = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&f))) { if (FAILED(f->EnumAdapters1(0, &prima))) prima = nullptr; f->Release(); }
    if (!prima || stessaScheda(a, prima)) { a->Release(); a = nullptr; }
    if (prima) prima->Release();
    return a;
}

// device sulla scheda scelta, o sulla predefinita se non riesce
inline HRESULT crea(UINT opzioni, ID3D11Device** dev, ID3D11DeviceContext** ctx) {
    D3D_FEATURE_LEVEL fl;
    if (IDXGIAdapter1* ad = schedaScelta()) {
        // (con una scheda esplicita il tipo di driver dev'essere UNKNOWN)
        const HRESULT hr = D3D11CreateDevice(ad, D3D_DRIVER_TYPE_UNKNOWN, nullptr, opzioni, nullptr, 0, D3D11_SDK_VERSION, dev, &fl, ctx);
        ad->Release();
        if (SUCCEEDED(hr)) return hr;
    }
    return D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, opzioni, nullptr, 0, D3D11_SDK_VERSION, dev, &fl, ctx);
}

// Creata alla prima richiesta; mai liberata (vive quanto FluidWin; se la GPU si perde FluidWin si riavvia da capo)
inline const Condivisa& condivisa() {
    static Condivisa g = [] {
        Condivisa c;
#ifdef FLUIDWIN_D3D_DEBUG
        // (solo build di debug: livello di debug di D3D11, serve la funzione "Strumenti grafici" di Windows; senza, si va avanti normali)
        if (SUCCEEDED(crea(D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_DEBUG, &c.dev, &c.ctx))) {
            ID3D11InfoQueue* q = nullptr;
            if (SUCCEEDED(c.dev->QueryInterface(__uuidof(ID3D11InfoQueue), (void**)&q))) { q->SetMessageCountLimit(4096); q->Release(); }
        } else
#endif
        if (FAILED(crea(D3D11_CREATE_DEVICE_BGRA_SUPPORT, &c.dev, &c.ctx))) return Condivisa{};
        // latenza minima: un solo fotogramma in coda (come facevano dock e genio)
        IDXGIDevice1* d1 = nullptr;
        if (SUCCEEDED(c.dev->QueryInterface(__uuidof(IDXGIDevice1), (void**)&d1))) { d1->SetMaximumFrameLatency(1); d1->Release(); }
        ID3D10Multithread* mt = nullptr;
        if (SUCCEEDED(c.ctx->QueryInterface(__uuidof(ID3D10Multithread), (void**)&mt))) { mt->SetMultithreadProtected(TRUE); mt->Release(); }
        return c;
    }();
    return g;
}

// la scheda (LUID) di una device
inline bool schedaDi(ID3D11Device* d, LUID& out) {
    if (!d) return false;
    IDXGIDevice* dd = nullptr; IDXGIAdapter* ad = nullptr; DXGI_ADAPTER_DESC ds{};
    bool ok = SUCCEEDED(d->QueryInterface(__uuidof(IDXGIDevice), (void**)&dd)) && SUCCEEDED(dd->GetAdapter(&ad)) && SUCCEEDED(ad->GetDesc(&ds));
    if (ok) out = ds.AdapterLuid;
    if (ad) ad->Release();
    if (dd) dd->Release();
    return ok;
}

// la scheda di una device (da rilasciare)
inline IDXGIAdapter1* schedaDi(ID3D11Device* d) {
    IDXGIDevice* dd = nullptr; IDXGIAdapter* b = nullptr; IDXGIAdapter1* a = nullptr;
    if (d && SUCCEEDED(d->QueryInterface(__uuidof(IDXGIDevice), (void**)&dd)) && SUCCEEDED(dd->GetAdapter(&b)) &&
        FAILED(b->QueryInterface(__uuidof(IDXGIAdapter1), (void**)&a))) a = nullptr;
    if (b) b->Release();
    if (dd) dd->Release();
    return a;
}

// Portatile aperto con FluidWin gia' acceso sulla scheda del monitor esterno: quella giusta ora e' un'altra? Si guarda solo
// a schermi cambiati (FluidWin si riavvia). Una volta sola per avvio: se la device li' non riesce non si riprova all'infinito
inline bool schedaCambiata() {
    static bool detto = false;
    if (detto || predefinita || !condivisa().dev) return false;
    IDXGIAdapter1* a = schedaPortatile();
    if (!a) return false;
    IDXGIAdapter1* mia = schedaDi(condivisa().dev);
    detto = mia && !stessaScheda(a, mia);
    if (mia) mia->Release();
    a->Release();
    return detto;
}

// Device sulla scheda 'l' per il dock (audit sul doppio schermo, causa A): sui portatili con due schede senza MUX il
// monitor esterno e' collegato alla NVIDIA e lo schermo del portatile alla Intel; disegnando tutto sulla scheda
// predefinita, cio' che stava sull'altro schermo veniva copiato da una scheda all'altra a ogni fotogramma. Se 'l' e' la
// scheda di condivisa() torna quella. 'variante' diversa da 0 (solo prove con --prova-gpu) da' una device separata
// anche sulla stessa scheda, per provare il passaggio su un PC con una scheda sola. Create su richiesta, mai liberate
// (come condivisa); se la creazione non riesce torna condivisa()
inline const Condivisa& per(const LUID& l, int variante = 0) {
    LUID base{};
    if (!variante && schedaDi(condivisa().dev, base) && base.LowPart == l.LowPart && base.HighPart == l.HighPart) return condivisa();
    struct Voce { LUID l; int v; Condivisa c; };
    static std::vector<Voce>* elenco = new std::vector<Voce>;   // (mai distrutto: le device vivono quanto FluidWin)
    for (const Voce& x : *elenco) if (x.l.LowPart == l.LowPart && x.l.HighPart == l.HighPart && x.v == variante) return x.c.dev ? x.c : condivisa();
    Voce n{l, variante, {}};
    IDXGIFactory1* f = nullptr; IDXGIAdapter1* ad = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&f))) {
        for (UINT i = 0; !ad && f->EnumAdapters1(i, &ad) != DXGI_ERROR_NOT_FOUND; i++) {
            DXGI_ADAPTER_DESC1 d{};
            if (FAILED(ad->GetDesc1(&d)) || d.AdapterLuid.LowPart != l.LowPart || d.AdapterLuid.HighPart != l.HighPart || (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) { ad->Release(); ad = nullptr; }
        }
        f->Release();
    }
    // Stessa scheda fisica con un altro LUID: gli schermi virtuali e USB (Parsec, Meta, DisplayLink: driver "indiretti")
    // compaiono come copie della scheda che li rende, con lo stesso modello e un LUID loro. Una device li' sarebbe una
    // seconda device sulla stessa GPU, con copie in piu' invece che in meno (misurato con lo schermo virtuale di Parsec:
    // tre voci "NVIDIA GeForce RTX 5080"). Si cambia solo per una scheda davvero diversa (Intel e NVIDIA)
    if (ad && !variante) {
        DXGI_ADAPTER_DESC1 d{}; ad->GetDesc1(&d);
        IDXGIDevice* dd = nullptr; IDXGIAdapter* ab = nullptr; DXGI_ADAPTER_DESC db{};
        if (condivisa().dev && SUCCEEDED(condivisa().dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dd)) && SUCCEEDED(dd->GetAdapter(&ab)) &&
            SUCCEEDED(ab->GetDesc(&db)) && db.VendorId == d.VendorId && db.DeviceId == d.DeviceId && db.SubSysId == d.SubSysId && db.Revision == d.Revision) {
            ad->Release(); ad = nullptr;
        }
        if (ab) ab->Release();
        if (dd) dd->Release();
        if (!ad) { elenco->push_back({l, variante, condivisa()}); return condivisa(); }
    }
    if (ad) {
        D3D_FEATURE_LEVEL fl;
        // (con una scheda esplicita il tipo di driver dev'essere UNKNOWN)
        if (SUCCEEDED(D3D11CreateDevice(ad, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                        D3D11_SDK_VERSION, &n.c.dev, &fl, &n.c.ctx))) {
            IDXGIDevice1* d1 = nullptr;
            if (SUCCEEDED(n.c.dev->QueryInterface(__uuidof(IDXGIDevice1), (void**)&d1))) { d1->SetMaximumFrameLatency(1); d1->Release(); }
            ID3D10Multithread* mt = nullptr;
            if (SUCCEEDED(n.c.ctx->QueryInterface(__uuidof(ID3D10Multithread), (void**)&mt))) { mt->SetMultithreadProtected(TRUE); mt->Release(); }
        }
        ad->Release();
    }
    elenco->push_back(n);   // (anche se non e' riuscita: non si riprova a ogni passaggio di schermo)
    return n.c.dev ? elenco->back().c : condivisa();
}

#ifdef FLUIDWIN_D3D_DEBUG
// (solo build di debug) Oggetti ancora vivi della device condivisa, una riga per oggetto, nel file f; torna il riassunto
// per tipo ("Texture2D 41, Buffer 12, ..."), oppure vuoto se il livello di debug non c'e'
inline std::string oggettiVivi(const wchar_t* f) {
    const Condivisa& c = condivisa();
    if (!c.dev) return {};
    ID3D11Debug* d = nullptr; ID3D11InfoQueue* q = nullptr;
    if (FAILED(c.dev->QueryInterface(__uuidof(ID3D11Debug), (void**)&d))) return {};
    if (FAILED(c.dev->QueryInterface(__uuidof(ID3D11InfoQueue), (void**)&q))) { d->Release(); return {}; }
    q->ClearStoredMessages(); q->SetMessageCountLimit(1000000);
    d->ReportLiveDeviceObjects(D3D11_RLDO_DETAIL);   // (anche gli oggetti interni di Direct2D e DirectComposition)
    std::map<std::string, int> conta;
    FILE* out = _wfopen(f, L"w");
    const UINT64 n = q->GetNumStoredMessages();
    for (UINT64 i = 0; i < n; i++) {
        SIZE_T l = 0;
        if (FAILED(q->GetMessage(i, nullptr, &l)) || !l) continue;
        std::vector<char> b(l);
        D3D11_MESSAGE* m = reinterpret_cast<D3D11_MESSAGE*>(b.data());
        if (FAILED(q->GetMessage(i, m, &l))) continue;
        const std::string s(m->pDescription, m->DescriptionByteLength ? m->DescriptionByteLength - 1 : 0);
        if (out) fprintf(out, "%s\n", s.c_str());
        const size_t p = s.find("Live ");
        if (p != std::string::npos) { const size_t e = s.find(' ', p + 5); conta[s.substr(p + 5, e == std::string::npos ? std::string::npos : e - p - 5)]++; }
    }
    if (out) fclose(out);
    q->ClearStoredMessages(); q->SetMessageCountLimit(4096);
    q->Release(); d->Release();
    std::string r;
    for (const auto& [t, k] : conta) r += t + " " + std::to_string(k) + ", ";
    return r;
}
#endif

}  // namespace gpu
