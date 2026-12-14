// Notifiche di Windows lette con l'API ufficiale UserNotificationListener (Windows.UI.Notifications.Management),
// la stessa che usano gli smartwatch e le app "companion". Funziona solo se nelle impostazioni della privacy
// e' consentito l'accesso alle notifiche; non mostra richieste da solo. MinGW non ha le intestazioni di questa
// classe: gli IID li si chiede all'oggetto stesso (GetIids) e i metodi si chiamano per posizione, nell'ordine
// delle intestazioni ufficiali (verificato su windows.ui.notifications.h e windows.applicationmodel.h).
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <roapi.h>
#include <winstring.h>
#include <inspectable.h>
#include <string>
#include <vector>
#include <unordered_map>
#include <algorithm>

namespace notifiche {

struct Notifica {
    UINT32 id = 0;
    std::wstring app, aumid, titolo, testo;
    INT64 quando = 0;   // FILETIME (100 ns dal 1601, UTC)
};

template <class F> static F metodo(void* o, int i) { return (F)(*(void***)o)[i]; }
static void rilascia(void* o) { if (o) ((IUnknown*)o)->Release(); }
static std::wstring testoDa(HSTRING s) {
    UINT32 n = 0; const wchar_t* p = WindowsGetStringRawBuffer(s, &n);
    std::wstring r(p ? p : L"", p ? n : 0);
    WindowsDeleteString(s);
    return r;
}

typedef HRESULT (STDMETHODCALLTYPE *FnPtr)(void*, void**);
typedef HRESULT (STDMETHODCALLTYPE *FnStr)(void*, HSTRING*);

class Lettore {
public:
    Lettore() = default;
    Lettore(const Lettore&) = delete;              // possiede un riferimento COM: niente copie
    Lettore& operator=(const Lettore&) = delete;

    // false se l'accesso alle notifiche non e' consentito (o l'API non c'e')
    bool permesso() { return prepara(); }

    // Rilascia l'oggetto di Windows. Va chiamata dal thread che l'ha usato, prima di RoUninitialize (audit
    // FW-AUDIT-011: prima non si rilasciava mai, un riferimento perso a ogni lettura avviata). Volutamente non nel
    // distruttore: due Lettore sono globali e si distruggerebbero all'uscita, forse dopo la chiusura di COM
    void chiudi() { if (ascolta) { rilascia(ascolta); ascolta = nullptr; } provato = false; copie.clear(); }

    // false = accesso non concesso o lettura non riuscita. *tutte (se dato): false se qualche elemento non si e' letto
    // (la lista ha solo quelli leggibili)
    bool leggi(std::vector<Notifica>& out, bool* tutte = nullptr) {
        if (tutte) *tutte = false;
        out.clear();
        if (!prepara()) return false;
        void* op = nullptr;
        // GetNotificationsAsync(NotificationKinds::Toast)
        if (FAILED(metodo<HRESULT (STDMETHODCALLTYPE*)(void*, UINT32, void**)>(ascolta, 10)(ascolta, 1, &op)) || !op) return false;
        static const IID IID_Async = {0x00000036, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};   // IAsyncInfo
        void* info = nullptr; ((IUnknown*)op)->QueryInterface(IID_Async, &info);
        int stato = 0;
        for (int i = 0; i < 400 && info; i++) {
            metodo<HRESULT (STDMETHODCALLTYPE*)(void*, int*)>(info, 7)(info, &stato);   // get_Status
            if (stato != 0) break;
            Sleep(1);
        }
        rilascia(info);
        void* vista = nullptr;
        if (stato == 1) metodo<FnPtr>(op, 8)(op, &vista);   // GetResults
        rilascia(op);
        if (!vista) return false;
        // Lettura incompleta (misura o un elemento o il suo ID illeggibili): la lista porta quelli leggibili e *tutte
        // resta falso. Chi riceve toglie dalla coda le notifiche assenti solo da una lista completa: una parziale ne
        // faceva sparire di valide (R20261121-120306-S2). Scartarla del tutto invece perdeva i banner nuovi e il centro
        // notifiche la prendeva per un permesso negato (R20261121-123420-S1 e S2)
        UINT32 n = 0;
        bool completa = SUCCEEDED(metodo<HRESULT (STDMETHODCALLTYPE*)(void*, UINT32*)>(vista, 7)(vista, &n));
        if (!completa) n = 0;
        // tutte (fino a 500): il limite di 50 serviva al disegno, ma troncava anche i numeri sulle icone e "Cancella
        // tutto" (R20261121-002056-S10). Chi disegna mostra le prime (le piu' recenti, dopo l'ordinamento qui sotto)
        // Una notifica gia' letta si prende dalla copia (gia' letta = stesso ID: Windows non riusa gli ID e il contenuto
        // di una notifica non cambia; un'app che la aggiorna ne crea una nuova). Prima ogni lettura, ogni 1,5 s, rileggeva
        // app, nome e testi di tutte: una decina di chiamate al servizio delle notifiche ciascuna, e il costo cresceva con
        // il numero di notifiche nel centro (misura del 29/11: questo thread consumava ~20 volte di piu')
        std::vector<UINT32> viste;
        for (UINT32 i = 0; i < n && i < 500; i++) {
            void* un = nullptr;
            if (FAILED(metodo<HRESULT (STDMETHODCALLTYPE*)(void*, UINT32, void**)>(vista, 6)(vista, i, &un)) || !un) { completa = false; continue; }
            Notifica x;
            if (FAILED(metodo<HRESULT (STDMETHODCALLTYPE*)(void*, UINT32*)>(un, 8)(un, &x.id))) { rilascia(un); completa = false; continue; }
            viste.push_back(x.id);
            if (auto c = copie.find(x.id); c != copie.end()) { rilascia(un); out.push_back(c->second); continue; }
            // nella copia va solo una lettura riuscita in tutto: con un errore di un attimo (dati mancanti) la notifica
            // si rilegge al giro dopo, come prima della copia (R20261129-175809-S1). Un oggetto assente con S_OK conta
            // come errore, tranne il binding ToastGeneric, che una notifica puo' non avere
            bool intera = true;
            auto ok = [&](HRESULT hr, void* const* o = nullptr) { if (FAILED(hr) || (o && !*o)) { intera = false; return false; } return true; };
            ok(metodo<HRESULT (STDMETHODCALLTYPE*)(void*, INT64*)>(un, 9)(un, &x.quando));
            void* app = nullptr;
            if (ok(metodo<FnPtr>(un, 7)(un, &app), &app)) {
                HSTRING s = nullptr;
                if (ok(metodo<FnStr>(app, 7)(app, &s))) x.aumid = testoDa(s);
                void* di = nullptr;
                if (ok(metodo<FnPtr>(app, 8)(app, &di), &di)) {
                    HSTRING d = nullptr; if (ok(metodo<FnStr>(di, 6)(di, &d))) x.app = testoDa(d);
                    rilascia(di);
                }
                rilascia(app);
            }
            void* no = nullptr;
            if (ok(metodo<FnPtr>(un, 6)(un, &no), &no)) {
                void* vis = nullptr;
                if (ok(metodo<FnPtr>(no, 8)(no, &vis), &vis)) {
                    HSTRING tg = nullptr; WindowsCreateString(L"ToastGeneric", 12, &tg);
                    void* bind = nullptr;
                    ok(metodo<HRESULT (STDMETHODCALLTYPE*)(void*, HSTRING, void**)>(vis, 9)(vis, tg, &bind));
                    WindowsDeleteString(tg);
                    if (bind) {
                        void* testi = nullptr;
                        if (ok(metodo<FnPtr>(bind, 11)(bind, &testi), &testi)) {
                            UINT32 k = 0; ok(metodo<HRESULT (STDMETHODCALLTYPE*)(void*, UINT32*)>(testi, 7)(testi, &k));
                            for (UINT32 j = 0; j < k; j++) {
                                void* el = nullptr;
                                if (!ok(metodo<HRESULT (STDMETHODCALLTYPE*)(void*, UINT32, void**)>(testi, 6)(testi, j, &el), &el)) continue;
                                HSTRING t = nullptr;
                                if (ok(metodo<FnStr>(el, 6)(el, &t))) {
                                    std::wstring s = testoDa(t);
                                    if (j == 0) x.titolo = s;
                                    else if (!s.empty()) x.testo += (x.testo.empty() ? L"" : L" ") + s;
                                }
                                rilascia(el);
                            }
                            rilascia(testi);
                        }
                        rilascia(bind);
                    }
                    rilascia(vis);
                }
                rilascia(no);
            }
            rilascia(un);
            for (auto& c : x.titolo) if (c == L'\n' || c == L'\r') c = L' ';
            for (auto& c : x.testo) if (c == L'\n' || c == L'\r') c = L' ';
            if (intera) copie[x.id] = x;
            out.push_back(std::move(x));
        }
        rilascia(vista);
        // copie di notifiche non piu' presenti: via quando la lista e' completa (in una parziale un'assente puo' esserci
        // ancora); un limite comunque, se le letture restassero parziali
        if (completa && n <= 500) {
            std::sort(viste.begin(), viste.end());
            std::erase_if(copie, [&](const auto& c) { return !std::binary_search(viste.begin(), viste.end(), c.first); });
        }
        else if (copie.size() > 1000) copie.clear();
        if (tutte) *tutte = completa && n <= 500;   // (oltre 500 la lista e' tagliata: non e' completa)
        std::sort(out.begin(), out.end(), [](const Notifica& a, const Notifica& b) { return a.quando > b.quando; });
        return true;
    }

    void rimuovi(UINT32 id) { if (prepara()) metodo<HRESULT (STDMETHODCALLTYPE*)(void*, UINT32)>(ascolta, 13)(ascolta, id); }
    // ClearNotifications per le app desktop non ha effetto: si toglie una notifica alla volta (questo funziona)
    void cancellaTutte() {
        std::vector<Notifica> tutte;
        if (!leggi(tutte)) return;
        for (const auto& n : tutte) rimuovi(n.id);
    }

private:
    void* ascolta = nullptr;   // IUserNotificationListener
    std::unordered_map<UINT32, Notifica> copie;   // notifiche gia' lette, per ID (vedi leggi)
    bool provato = false;
    ULONGLONG tProva = 0;

    bool prepara() {
        if (ascolta) return true;
        // permesso negato: si riprova al massimo ogni 5 s (l'utente puo' averlo appena concesso)
        if (provato && GetTickCount64() - tProva < 5000) return false;
        provato = true; tProva = GetTickCount64();
        HSTRING cl = nullptr; const wchar_t* nome = L"Windows.UI.Notifications.Management.UserNotificationListener";
        WindowsCreateString(nome, (UINT32)wcslen(nome), &cl);
        IInspectable* fab = nullptr;
        const HRESULT hr = RoGetActivationFactory(cl, __uuidof(IInspectable), (void**)&fab);
        WindowsDeleteString(cl);
        if (FAILED(hr) || !fab) return false;
        // Le interfacce esatte dell'SDK (windows.ui.notifications.management.h, 10.0.26100): prima si prendeva la prima
        // interfaccia diversa da IActivationFactory, e su un'implementazione con un altro ordine lo slot 6 o 7 poteva
        // essere il metodo di un'altra interfaccia (R20261121-002056-S3). Primo metodo di Statics: get_Current
        static const IID IID_Statics = {0xff6123cf, 0x4386, 0x4aa3, {0xb7, 0x3d, 0xb8, 0x04, 0xe5, 0xb6, 0x3b, 0x23}};
        static const IID IID_Ascolta = {0x62553e41, 0x8a06, 0x4cef, {0x82, 0x15, 0x60, 0x33, 0xa5, 0xbe, 0x4b, 0x03}};
        void* stat = nullptr;
        fab->QueryInterface(IID_Statics, &stat);
        fab->Release();
        if (!stat) return false;
        IInspectable* corrente = nullptr;
        metodo<FnPtr>(stat, 6)(stat, (void**)&corrente);
        rilascia(stat);
        if (!corrente) return false;
        corrente->QueryInterface(IID_Ascolta, &ascolta);
        corrente->Release();
        if (!ascolta) return false;
        int accesso = 0;
        metodo<HRESULT (STDMETHODCALLTYPE*)(void*, int*)>(ascolta, 7)(ascolta, &accesso);   // GetAccessStatus
        if (accesso != 1) { rilascia(ascolta); ascolta = nullptr; return false; }
        return true;
    }
};

} // namespace notifiche
