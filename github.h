#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#include <wincred.h>
#include <wincrypt.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace github {

enum class Stato { Disattivo, Caricamento, Pronto, NonAutenticato, RateLimit, Errore };
enum class Modalita { Triage = 0, Actions = 1, Inbox = 2, Pulse = 3 };
enum class EsitoCI { Sconosciuto, InCorso, Successo, Fallito, Annullato };
enum class SorgenteAuth { Nessuna, ManualePAT, CredManager, GhCli, SoloUtente };

struct VoceTriage {
    std::wstring repo;
    int numero = 0;
    std::wstring titolo;
    std::wstring autore;
    std::wstring stato;
    std::wstring url;
    std::wstring aggiornato;
    bool bozza = false;
    bool richiedeReview = false;
};

struct CorsaCI {
    ULONGLONG id = 0;
    std::wstring repo;
    std::wstring workflow;
    std::wstring ramo;
    std::wstring messaggio;
    std::wstring url;
    std::wstring aggiornato;
    EsitoCI esito = EsitoCI::Sconosciuto;
};

struct Notifica {
    std::wstring id;
    std::wstring repo;
    std::wstring titolo;
    std::wstring tipo;
    std::wstring motivo;
    std::wstring url;
    std::wstring aggiornato;
    bool nonLetta = true;
};

struct GiornoContributi {
    std::wstring data;
    int conteggio = 0;
    int livello = 0;
};

struct Riepilogo {
    Stato stato = Stato::Disattivo;
    SorgenteAuth sorgenteAuth = SorgenteAuth::Nessuna;
    std::wstring utente;
    std::wstring nomeUtente;
    std::wstring errore;
    std::vector<VoceTriage> triage;
    std::vector<CorsaCI> actions;
    std::vector<Notifica> inbox;
    std::vector<GiornoContributi> heatmap;
    int commitOggi = 0;
    int streakGiorni = 0;
    int totaleContributi = 0;
    int rateLimitRimanente = -1;
    int ultimoStatusHttp = 0;
    int risposte304 = 0;
    ULONGLONG ultimoAggiornamentoMs = 0;
};

namespace detail {

inline constexpr const wchar_t* REG_CHIAVE = L"Software\\FluidWin\\Impostazioni";
inline constexpr const wchar_t* REG_TOKEN = L"GitHubToken";
inline constexpr const wchar_t* REG_UTENTE = L"GitHubUtente";

inline std::wstring daUtf8(const std::string& s) {
    if (s.empty()) return L"";
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

inline std::string aUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

inline std::string trimAscii(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n' || s.back() == '\0')) s.pop_back();
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) i++;
    if (i > 0) s.erase(0, i);
    return s;
}

inline std::wstring trimWide(std::wstring w) {
    while (!w.empty() && (w.back() == L' ' || w.back() == L'\t' || w.back() == L'\r' || w.back() == L'\n' || w.back() == L'\0')) w.pop_back();
    size_t i = 0;
    while (i < w.size() && (w[i] == L' ' || w[i] == L'\t' || w[i] == L'\r' || w[i] == L'\n')) i++;
    if (i > 0) w.erase(0, i);
    return w;
}

inline std::wstring urlEncode(const std::wstring& w) {
    const std::string u = aUtf8(w);
    std::wstring o;
    for (unsigned char c : u) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            o += (wchar_t)c;
        } else {
            wchar_t b[4];
            swprintf(b, 4, L"%%%02X", c);
            o += b;
        }
    }
    return o;
}

// ---- DPAPI (caricamento dinamico di crypt32.dll, come appunti.h) ----

using FnCryptProtectData = BOOL (WINAPI*)(
    DATA_BLOB*, LPCWSTR, DATA_BLOB*, PVOID, CRYPTPROTECT_PROMPTSTRUCT*, DWORD, DATA_BLOB*);
using FnCryptUnprotectData = BOOL (WINAPI*)(
    DATA_BLOB*, LPWSTR*, DATA_BLOB*, PVOID, CRYPTPROTECT_PROMPTSTRUCT*, DWORD, DATA_BLOB*);

inline bool caricaDpapi(FnCryptProtectData& fnProt, FnCryptUnprotectData& fnUnprot) {
    static HMODULE mod = LoadLibraryW(L"crypt32.dll");
    static FnCryptProtectData pProt = mod
        ? reinterpret_cast<FnCryptProtectData>(reinterpret_cast<void*>(GetProcAddress(mod, "CryptProtectData")))
        : nullptr;
    static FnCryptUnprotectData pUnprot = mod
        ? reinterpret_cast<FnCryptUnprotectData>(reinterpret_cast<void*>(GetProcAddress(mod, "CryptUnprotectData")))
        : nullptr;
    fnProt = pProt;
    fnUnprot = pUnprot;
    return fnProt != nullptr && fnUnprot != nullptr;
}

inline DATA_BLOB entropiaDpapi() {
    static constexpr char ENTROPIA[] = "FluidWin.GitHub.v1";
    return DATA_BLOB{ (DWORD)(sizeof(ENTROPIA) - 1), const_cast<BYTE*>(reinterpret_cast<const BYTE*>(ENTROPIA)) };
}

inline bool dpapiProteggi(const std::string& in, std::vector<BYTE>& out) {
    out.clear();
    if (in.empty() || in.size() > 8192) return false;
    FnCryptProtectData fnProt = nullptr;
    FnCryptUnprotectData fnUnprot = nullptr;
    if (!caricaDpapi(fnProt, fnUnprot)) return false;
    DATA_BLOB blobIn{ (DWORD)in.size(), const_cast<BYTE*>(reinterpret_cast<const BYTE*>(in.data())) };
    DATA_BLOB ent = entropiaDpapi();
    DATA_BLOB blobOut{};
    if (!fnProt(&blobIn, L"FluidWin GitHub Token", &ent, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &blobOut)) return false;
    if (blobOut.pbData && blobOut.cbData > 0) out.assign(blobOut.pbData, blobOut.pbData + blobOut.cbData);
    if (blobOut.pbData) LocalFree(blobOut.pbData);
    return !out.empty();
}

inline bool dpapiSproteggi(const std::vector<BYTE>& in, std::string& out) {
    out.clear();
    if (in.empty()) return false;
    FnCryptProtectData fnProt = nullptr;
    FnCryptUnprotectData fnUnprot = nullptr;
    if (!caricaDpapi(fnProt, fnUnprot)) return false;
    DATA_BLOB blobIn{ (DWORD)in.size(), const_cast<BYTE*>(in.data()) };
    DATA_BLOB ent = entropiaDpapi();
    DATA_BLOB blobOut{};
    if (!fnUnprot(&blobIn, nullptr, &ent, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &blobOut)) return false;
    if (blobOut.pbData && blobOut.cbData > 0) out.assign(reinterpret_cast<const char*>(blobOut.pbData), blobOut.cbData);
    if (blobOut.pbData) {
        SecureZeroMemory(blobOut.pbData, blobOut.cbData);
        LocalFree(blobOut.pbData);
    }
    return !out.empty();
}

// ---- Windows Credential Manager (caricamento dinamico di advapi32.dll) ----

using FnCredReadW = BOOL (WINAPI*)(LPCWSTR, DWORD, DWORD, PCREDENTIALW*);
using FnCredFree = VOID (WINAPI*)(PVOID);

inline std::string leggiTokenCredManager() {
    static HMODULE mod = LoadLibraryW(L"advapi32.dll");
    static FnCredReadW fnRead = mod
        ? reinterpret_cast<FnCredReadW>(reinterpret_cast<void*>(GetProcAddress(mod, "CredReadW")))
        : nullptr;
    static FnCredFree fnFree = mod
        ? reinterpret_cast<FnCredFree>(reinterpret_cast<void*>(GetProcAddress(mod, "CredFree")))
        : nullptr;
    if (!fnRead || !fnFree) return "";
    PCREDENTIALW cred = nullptr;
    if (!fnRead(L"git:https://github.com", CRED_TYPE_GENERIC, 0, &cred) || !cred) return "";
    std::string tok;
    if (cred->CredentialBlob && cred->CredentialBlobSize > 0 && cred->CredentialBlobSize <= 8192) {
        const BYTE* b = cred->CredentialBlob;
        const DWORD sz = cred->CredentialBlobSize;
        if (sz >= 2 && (sz % 2) == 0 && b[1] == 0) {
            std::wstring w(reinterpret_cast<const wchar_t*>(b), sz / 2);
            tok = trimAscii(aUtf8(w));
        } else {
            tok.assign(reinterpret_cast<const char*>(b), sz);
            tok = trimAscii(tok);
        }
    }
    fnFree(cred);
    return tok;
}

// ---- gh CLI (`gh auth token`) ----

inline std::string leggiTokenGhCli() {
    SECURITY_ATTRIBUTES sa{ sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE };
    HANDLE hRead = nullptr, hWrite = nullptr;
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) return "";
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = hWrite;
    si.hStdError = hWrite;

    wchar_t cmd[] = L"gh auth token";
    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(nullptr, cmd, nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(hWrite);
    if (!ok) {
        CloseHandle(hRead);
        return "";
    }

    std::string out;
    const ULONGLONG deadline = GetTickCount64() + 2000;
    for (;;) {
        DWORD avail = 0;
        if (PeekNamedPipe(hRead, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
            char buf[512];
            DWORD got = 0;
            if (ReadFile(hRead, buf, std::min<DWORD>(avail, sizeof(buf)), &got, nullptr) && got > 0) {
                if (out.size() + got <= 4096) out.append(buf, got);
            }
        }
        const DWORD waitRes = WaitForSingleObject(pi.hProcess, 25);
        if (waitRes == WAIT_OBJECT_0) {
            while (PeekNamedPipe(hRead, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
                char buf[512];
                DWORD got = 0;
                if (!ReadFile(hRead, buf, std::min<DWORD>(avail, sizeof(buf)), &got, nullptr) || !got) break;
                if (out.size() + got <= 4096) out.append(buf, got);
            }
            break;
        }
        if (GetTickCount64() >= deadline) {
            TerminateProcess(pi.hProcess, 1);
            break;
        }
    }

    DWORD exitCode = 1;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(hRead);

    if (exitCode != 0) return "";
    out = trimAscii(out);
    if (out.find(' ') != std::string::npos || out.find('\n') != std::string::npos) return "";
    return out;
}

// ---- Parser JSON minimale (ricorsivo) ----

struct JsonVal {
    enum Tipo { Null, Bool, Num, Str, Arr, Obj } tipo = Null;
    bool b = false;
    double n = 0.0;
    std::string s;
    std::vector<JsonVal> arr;
    std::map<std::string, JsonVal> obj;

    const JsonVal* get(const char* k) const {
        if (tipo != Obj) return nullptr;
        auto it = obj.find(k);
        return it == obj.end() ? nullptr : &it->second;
    }
    std::string str(const char* k) const {
        const JsonVal* v = get(k);
        return (v && v->tipo == Str) ? v->s : std::string{};
    }
    std::wstring wstr(const char* k) const { return daUtf8(str(k)); }
    double num(const char* k, double def = 0.0) const {
        const JsonVal* v = get(k);
        return (v && v->tipo == Num) ? v->n : def;
    }
    int integer(const char* k, int def = 0) const {
        const JsonVal* v = get(k);
        return (v && v->tipo == Num) ? (int)v->n : def;
    }
    bool boolean(const char* k, bool def = false) const {
        const JsonVal* v = get(k);
        return (v && v->tipo == Bool) ? v->b : def;
    }
};

class JsonParser {
    const std::string& src;
    size_t pos = 0;

    void skipWs() {
        while (pos < src.size() && (src[pos] == ' ' || src[pos] == '\t' || src[pos] == '\r' || src[pos] == '\n')) pos++;
    }

    static void appendUtf8(std::string& out, unsigned cp) {
        if (cp < 0x80) {
            out += (char)cp;
        } else if (cp < 0x800) {
            out += (char)(0xC0 | (cp >> 6));
            out += (char)(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += (char)(0xE0 | (cp >> 12));
            out += (char)(0x80 | ((cp >> 6) & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        } else {
            out += (char)(0xF0 | (cp >> 18));
            out += (char)(0x80 | ((cp >> 12) & 0x3F));
            out += (char)(0x80 | ((cp >> 6) & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        }
    }

    bool parseStr(std::string& out) {
        if (pos >= src.size() || src[pos] != '"') return false;
        pos++;
        out.clear();
        while (pos < src.size()) {
            const char c = src[pos++];
            if (c == '"') return true;
            if (c != '\\') { out += c; continue; }
            if (pos >= src.size()) return false;
            const char e = src[pos++];
            switch (e) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    if (pos + 4 > src.size()) return false;
                    unsigned cp = (unsigned)strtoul(src.substr(pos, 4).c_str(), nullptr, 16);
                    pos += 4;
                    if (cp >= 0xD800 && cp <= 0xDBFF && pos + 6 <= src.size() && src[pos] == '\\' && src[pos + 1] == 'u') {
                        const unsigned lo = (unsigned)strtoul(src.substr(pos + 2, 4).c_str(), nullptr, 16);
                        if (lo >= 0xDC00 && lo <= 0xDFFF) {
                            cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
                            pos += 6;
                        }
                    }
                    appendUtf8(out, cp);
                    break;
                }
                default: out += e; break;
            }
        }
        return false;
    }

public:
    explicit JsonParser(const std::string& s) : src(s) {}

    bool parse(JsonVal& out, int depth = 0) {
        if (depth > 64) return false;
        skipWs();
        if (pos >= src.size()) return false;
        const char c = src[pos];
        if (c == '{') {
            out = JsonVal{};
            out.tipo = JsonVal::Obj;
            pos++;
            skipWs();
            if (pos < src.size() && src[pos] == '}') { pos++; return true; }
            for (;;) {
                skipWs();
                std::string k;
                if (!parseStr(k)) return false;
                skipWs();
                if (pos >= src.size() || src[pos] != ':') return false;
                pos++;
                JsonVal v;
                if (!parse(v, depth + 1)) return false;
                out.obj[std::move(k)] = std::move(v);
                skipWs();
                if (pos >= src.size()) return false;
                if (src[pos] == '}') { pos++; return true; }
                if (src[pos] != ',') return false;
                pos++;
            }
        }
        if (c == '[') {
            out = JsonVal{};
            out.tipo = JsonVal::Arr;
            pos++;
            skipWs();
            if (pos < src.size() && src[pos] == ']') { pos++; return true; }
            for (;;) {
                JsonVal v;
                if (!parse(v, depth + 1)) return false;
                out.arr.push_back(std::move(v));
                skipWs();
                if (pos >= src.size()) return false;
                if (src[pos] == ']') { pos++; return true; }
                if (src[pos] != ',') return false;
                pos++;
            }
        }
        if (c == '"') {
            out = JsonVal{};
            out.tipo = JsonVal::Str;
            return parseStr(out.s);
        }
        if (src.compare(pos, 4, "true") == 0) { out = JsonVal{}; out.tipo = JsonVal::Bool; out.b = true; pos += 4; return true; }
        if (src.compare(pos, 5, "false") == 0) { out = JsonVal{}; out.tipo = JsonVal::Bool; out.b = false; pos += 5; return true; }
        if (src.compare(pos, 4, "null") == 0) { out = JsonVal{}; out.tipo = JsonVal::Null; pos += 4; return true; }
        char* endp = nullptr;
        const double num = strtod(src.c_str() + pos, &endp);
        if (endp == src.c_str() + pos) return false;
        out = JsonVal{};
        out.tipo = JsonVal::Num;
        out.n = num;
        pos = (size_t)(endp - src.c_str());
        return true;
    }
};

inline bool parseJson(const std::string& s, JsonVal& out) {
    if (s.empty()) return false;
    JsonParser p(s);
    return p.parse(out);
}

inline std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else out += c;
    }
    return out;
}

// ---- Helper date/URL ----

inline std::wstring oggiLocaleIso() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t b[16];
    swprintf(b, 16, L"%04u-%02u-%02u", st.wYear, st.wMonth, st.wDay);
    return b;
}

inline std::vector<std::wstring> ultimi84Giorni() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    st.wHour = 12; st.wMinute = 0; st.wSecond = 0; st.wMilliseconds = 0;
    FILETIME ft{};
    SystemTimeToFileTime(&st, &ft);
    ULARGE_INTEGER u{};
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    constexpr ULONGLONG DAY_100NS = 24ULL * 60ULL * 60ULL * 10000000ULL;

    std::vector<std::wstring> giorni(84);
    for (int i = 83; i >= 0; i--) {
        FILETIME ftDay{};
        ftDay.dwLowDateTime = u.LowPart;
        ftDay.dwHighDateTime = u.HighPart;
        SYSTEMTIME stDay{};
        FileTimeToSystemTime(&ftDay, &stDay);
        wchar_t b[16];
        swprintf(b, 16, L"%04u-%02u-%02u", stDay.wYear, stDay.wMonth, stDay.wDay);
        giorni[i] = b;
        u.QuadPart -= DAY_100NS;
    }
    return giorni;
}

inline std::wstring repoDaApiUrl(const std::string& url) {
    constexpr const char* PRE = "https://api.github.com/repos/";
    const size_t p = url.find(PRE);
    if (p == std::string::npos) return L"";
    return daUtf8(url.substr(p + strlen(PRE)));
}

inline std::wstring htmlUrlNotifica(const std::string& subjectUrl, const std::string& repoHtmlUrl) {
    constexpr const char* PRE = "https://api.github.com/repos/";
    if (subjectUrl.rfind(PRE, 0) == 0) {
        std::string rest = subjectUrl.substr(strlen(PRE));
        const size_t pulls = rest.find("/pulls/");
        if (pulls != std::string::npos) rest.replace(pulls, 7, "/pull/");
        return daUtf8("https://github.com/" + rest);
    }
    return daUtf8(repoHtmlUrl);
}

inline EsitoCI parseEsitoCI(const std::string& status, const std::string& conclusion) {
    if (status == "queued" || status == "in_progress" || status == "waiting" || status == "requested" || status == "pending") {
        return EsitoCI::InCorso;
    }
    if (conclusion == "success") return EsitoCI::Successo;
    if (conclusion == "failure" || conclusion == "timed_out" || conclusion == "action_required" || conclusion == "startup_failure") {
        return EsitoCI::Fallito;
    }
    if (conclusion == "cancelled" || conclusion == "skipped") return EsitoCI::Annullato;
    return EsitoCI::Sconosciuto;
}

inline int parseLivelloContributi(const std::string& level) {
    if (level == "FIRST_QUARTILE") return 1;
    if (level == "SECOND_QUARTILE") return 2;
    if (level == "THIRD_QUARTILE") return 3;
    if (level == "FOURTH_QUARTILE") return 4;
    return 0;
}

}  // namespace detail

// ---- Helper pubblici per registro/token ----

inline bool salvaTokenPAT(const std::wstring& token) {
    const std::string utf8 = detail::trimAscii(detail::aUtf8(token));
    if (utf8.empty()) {
        const LSTATUS st = RegDeleteKeyValueW(HKEY_CURRENT_USER, detail::REG_CHIAVE, detail::REG_TOKEN);
        return st == ERROR_SUCCESS || st == ERROR_FILE_NOT_FOUND;
    }
    std::vector<BYTE> enc;
    if (!detail::dpapiProteggi(utf8, enc)) return false;
    const LSTATUS st = RegSetKeyValueW(
        HKEY_CURRENT_USER, detail::REG_CHIAVE, detail::REG_TOKEN,
        REG_BINARY, enc.data(), (DWORD)enc.size());
    return st == ERROR_SUCCESS;
}

inline bool haTokenPAT() {
    DWORD type = 0, cb = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, detail::REG_CHIAVE, detail::REG_TOKEN, RRF_RT_REG_BINARY, &type, nullptr, &cb) != ERROR_SUCCESS || cb == 0) {
        return false;
    }
    std::vector<BYTE> enc(cb);
    if (RegGetValueW(HKEY_CURRENT_USER, detail::REG_CHIAVE, detail::REG_TOKEN, RRF_RT_REG_BINARY, &type, enc.data(), &cb) != ERROR_SUCCESS) {
        return false;
    }
    enc.resize(cb);
    std::string dec;
    const bool ok = detail::dpapiSproteggi(enc, dec);
    if (!dec.empty()) SecureZeroMemory(dec.data(), dec.size());
    return ok;
}

inline bool rimuoviTokenPAT() {
    const LSTATUS st = RegDeleteKeyValueW(HKEY_CURRENT_USER, detail::REG_CHIAVE, detail::REG_TOKEN);
    return st == ERROR_SUCCESS || st == ERROR_FILE_NOT_FOUND;
}

inline bool salvaUtenteManuale(const std::wstring& utente) {
    const std::wstring clean = detail::trimWide(utente);
    if (clean.empty()) {
        const LSTATUS st = RegDeleteKeyValueW(HKEY_CURRENT_USER, detail::REG_CHIAVE, detail::REG_UTENTE);
        return st == ERROR_SUCCESS || st == ERROR_FILE_NOT_FOUND;
    }
    const LSTATUS st = RegSetKeyValueW(
        HKEY_CURRENT_USER, detail::REG_CHIAVE, detail::REG_UTENTE,
        REG_SZ, clean.c_str(), (DWORD)((clean.size() + 1) * sizeof(wchar_t)));
    return st == ERROR_SUCCESS;
}

inline std::wstring leggiUtenteManuale() {
    wchar_t buf[128] = {};
    DWORD cb = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER, detail::REG_CHIAVE, detail::REG_UTENTE, RRF_RT_REG_SZ, nullptr, buf, &cb) != ERROR_SUCCESS) {
        return L"";
    }
    return detail::trimWide(buf);
}

class Monitor {
public:
    Monitor() {
        InitializeCriticalSection(&cs);
        evSveglia = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        evStop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    }

    ~Monitor() {
        ferma(400);
        if (evSveglia) CloseHandle(evSveglia);
        if (evStop) CloseHandle(evStop);
        DeleteCriticalSection(&cs);
    }

    Monitor(const Monitor&) = delete;
    Monitor& operator=(const Monitor&) = delete;

    std::atomic<bool> pronto{false};

    void avvia(HWND hwnd, UINT msg) {
        EnterCriticalSection(&cs);
        finestra = hwnd;
        messaggio = msg;
        if (threadLavoro) {
            LeaveCriticalSection(&cs);
            SetEvent(evSveglia);
            return;
        }
        ResetEvent(evStop);
        ResetEvent(evSveglia);
        dati.stato = Stato::Caricamento;
        threadLavoro = CreateThread(nullptr, 0, workerProc, this, 0, nullptr);
        LeaveCriticalSection(&cs);
    }

    bool ferma(DWORD timeoutMs = 400) {
        HANDLE h = nullptr;
        EnterCriticalSection(&cs);
        h = threadLavoro;
        LeaveCriticalSection(&cs);
        if (evStop) SetEvent(evStop);
        if (h) {
            const DWORD res = WaitForSingleObject(h, timeoutMs);
            if (res == WAIT_OBJECT_0) {
                CloseHandle(h);
                EnterCriticalSection(&cs);
                threadLavoro = nullptr;
                LeaveCriticalSection(&cs);
                return true;
            }
            return false;
        }
        return true;
    }

    void aggiornaOra() {
        if (evSveglia) SetEvent(evSveglia);
    }

    void impostaIntervalloSec(int sec) {
        const int clamped = std::clamp(sec, 30, 3600);
        intervalloSec.store(clamped);
        if (evSveglia) SetEvent(evSveglia);
    }

    Riepilogo istantanea() {
        EnterCriticalSection(&cs);
        Riepilogo r = dati;
        LeaveCriticalSection(&cs);
        return r;
    }

    void segnaNotificaLetta(const std::wstring& id) {
        if (id.empty()) return;
        EnterCriticalSection(&cs);
        for (auto it = dati.inbox.begin(); it != dati.inbox.end(); ++it) {
            if (it->id == id) {
                dati.inbox.erase(it);
                break;
            }
        }
        codaLette.push_back(detail::aUtf8(id));
        LeaveCriticalSection(&cs);
        pronto = true;
        if (evSveglia) SetEvent(evSveglia);
    }

private:
    struct CacheEntry {
        std::wstring etag;
        std::string body;
    };

    struct AuthInfo {
        SorgenteAuth sorgente = SorgenteAuth::Nessuna;
        std::string token;
        std::wstring utenteManuale;
    };

    CRITICAL_SECTION cs{};
    Riepilogo dati;
    HWND finestra = nullptr;
    UINT messaggio = 0;
    HANDLE threadLavoro = nullptr;
    HANDLE evSveglia = nullptr;
    HANDLE evStop = nullptr;
    std::atomic<int> intervalloSec{120};
    std::vector<std::string> codaLette;

    // Cache del worker (usata solo dal thread di lavoro)
    std::unordered_map<std::string, CacheEntry> etagCache;
    std::string ghCliTokenCache;
    bool ghCliChecked = false;
    bool credManagerInvalid = false;

    static std::string leggiTokenPAT() {
        DWORD type = 0, cb = 0;
        if (RegGetValueW(HKEY_CURRENT_USER, detail::REG_CHIAVE, detail::REG_TOKEN, RRF_RT_REG_BINARY, &type, nullptr, &cb) != ERROR_SUCCESS || cb == 0) {
            return "";
        }
        std::vector<BYTE> enc(cb);
        if (RegGetValueW(HKEY_CURRENT_USER, detail::REG_CHIAVE, detail::REG_TOKEN, RRF_RT_REG_BINARY, &type, enc.data(), &cb) != ERROR_SUCCESS) {
            return "";
        }
        enc.resize(cb);
        std::string dec;
        if (!detail::dpapiSproteggi(enc, dec)) return "";
        return detail::trimAscii(dec);
    }

    AuthInfo risolviAuth() {
        AuthInfo a;
        std::string pat = leggiTokenPAT();
        if (!pat.empty()) {
            a.sorgente = SorgenteAuth::ManualePAT;
            a.token = std::move(pat);
            return a;
        }
        if (!credManagerInvalid) {
            std::string cred = detail::leggiTokenCredManager();
            if (!cred.empty()) {
                a.sorgente = SorgenteAuth::CredManager;
                a.token = std::move(cred);
                return a;
            }
        }
        if (!ghCliChecked) {
            ghCliTokenCache = detail::leggiTokenGhCli();
            ghCliChecked = true;
        }
        if (!ghCliTokenCache.empty()) {
            a.sorgente = SorgenteAuth::GhCli;
            a.token = ghCliTokenCache;
            return a;
        }
        const std::wstring manuale = leggiUtenteManuale();
        if (!manuale.empty()) {
            a.sorgente = SorgenteAuth::SoloUtente;
            a.utenteManuale = manuale;
            return a;
        }
        return a;
    }

    struct HttpResp {
        DWORD status = 0;
        int rateRemaining = -1;
        std::string body;
        bool ok = false;
        bool fromCache = false;
    };

    static std::wstring queryHeaderStr(HINTERNET hReq, const wchar_t* name) {
        wchar_t buf[256] = {};
        DWORD len = sizeof(buf);
        if (WinHttpQueryHeaders(hReq, WINHTTP_QUERY_CUSTOM, name, buf, &len, WINHTTP_NO_HEADER_INDEX)) {
            return std::wstring(buf, len / sizeof(wchar_t));
        }
        return L"";
    }

    HttpResp httpRequest(
        HINTERNET hConn,
        const wchar_t* method,
        const std::wstring& path,
        const std::string& token,
        const std::string& postBody,
        const std::string& cacheKey)
    {
        HttpResp res;
        if (!hConn) return res;

        HINTERNET hReq = WinHttpOpenRequest(
            hConn, method, path.c_str(), nullptr,
            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
        if (!hReq) return res;

        std::wstring hdrs = L"Accept: application/vnd.github+json\r\nX-GitHub-Api-Version: 2022-11-28\r\n";
        if (!token.empty()) hdrs += L"Authorization: Bearer " + detail::daUtf8(token) + L"\r\n";
        if (!postBody.empty()) hdrs += L"Content-Type: application/json\r\n";

        auto cacheIt = cacheKey.empty() ? etagCache.end() : etagCache.find(cacheKey);
        if (cacheIt != etagCache.end() && !cacheIt->second.etag.empty()) {
            hdrs += L"If-None-Match: " + cacheIt->second.etag + L"\r\n";
        }

        const void* bodyPtr = postBody.empty() ? WINHTTP_NO_REQUEST_DATA : postBody.data();
        const DWORD bodyLen = (DWORD)postBody.size();

        if (WinHttpSendRequest(hReq, hdrs.c_str(), (DWORD)hdrs.size(), const_cast<void*>(bodyPtr), bodyLen, bodyLen, 0) &&
            WinHttpReceiveResponse(hReq, nullptr)) {
            DWORD status = 0, ls = sizeof(status);
            if (WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &ls, WINHTTP_NO_HEADER_INDEX)) {
                res.status = status;
                const std::wstring remStr = queryHeaderStr(hReq, L"X-RateLimit-Remaining");
                if (!remStr.empty()) res.rateRemaining = _wtoi(remStr.c_str());

                if (status == 304 && cacheIt != etagCache.end()) {
                    res.body = cacheIt->second.body;
                    res.ok = true;
                    res.fromCache = true;
                } else {
                    DWORD avail = 0;
                    while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0 && res.body.size() < 4 * 1024 * 1024) {
                        std::string chunk(avail, '\0');
                        DWORD read = 0;
                        if (!WinHttpReadData(hReq, chunk.data(), avail, &read) || !read) break;
                        res.body.append(chunk.data(), read);
                    }
                    if (status >= 200 && status < 300) {
                        res.ok = true;
                        if (!cacheKey.empty()) {
                            const std::wstring etag = queryHeaderStr(hReq, L"ETag");
                            if (!etag.empty()) {
                                etagCache[cacheKey] = CacheEntry{ etag, res.body };
                            }
                        }
                    }
                }
            }
        }

        WinHttpCloseHandle(hReq);
        return res;
    }

    static void aggiungiTriageDaSearch(const detail::JsonVal& root, bool asReviewer, std::vector<VoceTriage>& out) {
        const detail::JsonVal* items = root.get("items");
        if (!items || items->tipo != detail::JsonVal::Arr) return;
        for (const auto& it : items->arr) {
            if (it.tipo != detail::JsonVal::Obj) continue;
            const int num = it.integer("number");
            const std::wstring repo = detail::repoDaApiUrl(it.str("repository_url"));
            if (num <= 0 || repo.empty()) continue;

            bool found = false;
            for (auto& existing : out) {
                if (existing.numero == num && existing.repo == repo) {
                    if (asReviewer) existing.richiedeReview = true;
                    found = true;
                    break;
                }
            }
            if (found) continue;

            VoceTriage v;
            v.repo = repo;
            v.numero = num;
            v.titolo = it.wstr("title");
            if (const auto* u = it.get("user")) v.autore = u->wstr("login");
            v.stato = it.wstr("state");
            v.url = it.wstr("html_url");
            v.aggiornato = it.wstr("updated_at");
            v.bozza = it.boolean("draft", false);
            v.richiedeReview = asReviewer;
            out.push_back(std::move(v));
        }
    }

    static void calcolaStreakECommitOggi(Riepilogo& r) {
        if (r.heatmap.empty()) return;
        const std::wstring oggi = detail::oggiLocaleIso();
        int idxOggi = -1;
        for (int i = (int)r.heatmap.size() - 1; i >= 0; i--) {
            if (r.heatmap[i].data == oggi) { idxOggi = i; break; }
        }
        if (idxOggi >= 0) {
            r.commitOggi = r.heatmap[idxOggi].conteggio;
        } else {
            r.commitOggi = r.heatmap.back().conteggio;
            idxOggi = (int)r.heatmap.size() - 1;
        }

        int streak = 0;
        int start = idxOggi;
        if (start >= 0 && r.heatmap[start].conteggio == 0 && start > 0) start--;
        for (int i = start; i >= 0; i--) {
            if (r.heatmap[i].conteggio > 0) streak++;
            else break;
        }
        r.streakGiorni = streak;
    }

    void scaricaTutto(Riepilogo& nuovo) {
        AuthInfo auth = risolviAuth();
        nuovo.sorgenteAuth = auth.sorgente;
        if (auth.sorgente == SorgenteAuth::Nessuna) {
            nuovo.stato = Stato::NonAutenticato;
            return;
        }

        HINTERNET hSess = WinHttpOpen(L"FluidWin/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!hSess) {
            nuovo.stato = Stato::Errore;
            nuovo.errore = L"WinHttpOpen failed";
            return;
        }
        WinHttpSetTimeouts(hSess, 5000, 5000, 10000, 10000);
        HINTERNET hConn = WinHttpConnect(hSess, L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
        if (!hConn) {
            WinHttpCloseHandle(hSess);
            nuovo.stato = Stato::Errore;
            nuovo.errore = L"WinHttpConnect failed";
            return;
        }

        auto trackResp = [&](const HttpResp& r) {
            if (r.status > 0) nuovo.ultimoStatusHttp = (int)r.status;
            if (r.rateRemaining >= 0) nuovo.rateLimitRimanente = r.rateRemaining;
            if (r.fromCache) nuovo.risposte304++;
        };

        // 0. Svuota coda notifiche da segnare lette
        std::vector<std::string> lette;
        EnterCriticalSection(&cs);
        lette.swap(codaLette);
        LeaveCriticalSection(&cs);
        if (!auth.token.empty()) {
            for (const auto& nid : lette) {
                httpRequest(hConn, L"PATCH", L"/notifications/threads/" + detail::daUtf8(nid), auth.token, "", "");
            }
        }

        // 1. Identita' utente (con fallback a GhCli se CredManager restituisce 401)
        for (int tentativo = 0; tentativo < 2; tentativo++) {
            if (!auth.token.empty()) {
                const HttpResp rUser = httpRequest(hConn, L"GET", L"/user", auth.token, "", "user");
                trackResp(rUser);
                if (rUser.status == 401) {
                    if (auth.sorgente == SorgenteAuth::CredManager) {
                        credManagerInvalid = true;
                        etagCache.erase("user");
                        auth = risolviAuth();
                        nuovo.sorgenteAuth = auth.sorgente;
                        if (auth.sorgente != SorgenteAuth::Nessuna) continue;
                    }
                    if (auth.sorgente == SorgenteAuth::GhCli) ghCliChecked = false;
                    WinHttpCloseHandle(hConn);
                    WinHttpCloseHandle(hSess);
                    nuovo.stato = Stato::NonAutenticato;
                    nuovo.errore = L"HTTP 401";
                    return;
                }
                if ((rUser.status == 403 || rUser.status == 429) && rUser.rateRemaining == 0) {
                    WinHttpCloseHandle(hConn);
                    WinHttpCloseHandle(hSess);
                    nuovo.stato = Stato::RateLimit;
                    nuovo.errore = L"Rate limit";
                    return;
                }
                detail::JsonVal jUser;
                if (rUser.ok && detail::parseJson(rUser.body, jUser)) {
                    nuovo.utente = jUser.wstr("login");
                    nuovo.nomeUtente = jUser.wstr("name");
                }
            } else {
                nuovo.utente = auth.utenteManuale;
            }
            break;
        }

        if (nuovo.utente.empty()) {
            WinHttpCloseHandle(hConn);
            WinHttpCloseHandle(hSess);
            nuovo.stato = Stato::Errore;
            nuovo.errore = L"Missing GitHub login";
            return;
        }

        const std::wstring loginEnc = detail::urlEncode(nuovo.utente);

        // 2. Triage PR (authored + review-requested)
        {
            const std::wstring qAuth = L"/search/issues?q=is%3Apr+is%3Aopen+author%3A" + loginEnc + L"&sort=updated&order=desc&per_page=10";
            const HttpResp r1 = httpRequest(hConn, L"GET", qAuth, auth.token, "", "triage_author");
            trackResp(r1);
            detail::JsonVal j1;
            if (r1.ok && detail::parseJson(r1.body, j1)) aggiungiTriageDaSearch(j1, false, nuovo.triage);

            const std::wstring qRev = L"/search/issues?q=is%3Apr+is%3Aopen+review-requested%3A" + loginEnc + L"&sort=updated&order=desc&per_page=10";
            const HttpResp r2 = httpRequest(hConn, L"GET", qRev, auth.token, "", "triage_review");
            trackResp(r2);
            detail::JsonVal j2;
            if (r2.ok && detail::parseJson(r2.body, j2)) aggiungiTriageDaSearch(j2, true, nuovo.triage);

            std::sort(nuovo.triage.begin(), nuovo.triage.end(), [](const VoceTriage& a, const VoceTriage& b) {
                return a.aggiornato > b.aggiornato;
            });
            if (nuovo.triage.size() > 15) nuovo.triage.resize(15);
        }

        // 3. Inbox notifiche (solo con token)
        if (!auth.token.empty()) {
            const HttpResp rNotif = httpRequest(hConn, L"GET", L"/notifications?all=false&per_page=20", auth.token, "", "notifications");
            trackResp(rNotif);
            detail::JsonVal jNotif;
            if (rNotif.ok && detail::parseJson(rNotif.body, jNotif) && jNotif.tipo == detail::JsonVal::Arr) {
                for (const auto& it : jNotif.arr) {
                    if (it.tipo != detail::JsonVal::Obj) continue;
                    Notifica n;
                    n.id = it.wstr("id");
                    n.motivo = it.wstr("reason");
                    n.aggiornato = it.wstr("updated_at");
                    n.nonLetta = it.boolean("unread", true);
                    std::string subjUrl, repoHtml;
                    if (const auto* subj = it.get("subject")) {
                        n.titolo = subj->wstr("title");
                        n.tipo = subj->wstr("type");
                        subjUrl = subj->str("url");
                    }
                    if (const auto* rep = it.get("repository")) {
                        n.repo = rep->wstr("full_name");
                        repoHtml = rep->str("html_url");
                    }
                    n.url = detail::htmlUrlNotifica(subjUrl, repoHtml);
                    if (!n.id.empty()) nuovo.inbox.push_back(std::move(n));
                }
            }
        }

        // 4. Actions CI runs (top 5 repo spinte di recente)
        {
            const std::wstring reposPath = !auth.token.empty()
                ? L"/user/repos?sort=pushed&per_page=5"
                : (L"/users/" + loginEnc + L"/repos?sort=pushed&per_page=5");
            const HttpResp rRepos = httpRequest(hConn, L"GET", reposPath, auth.token, "", "repos_pushed");
            trackResp(rRepos);
            detail::JsonVal jRepos;
            if (rRepos.ok && detail::parseJson(rRepos.body, jRepos) && jRepos.tipo == detail::JsonVal::Arr) {
                for (const auto& rep : jRepos.arr) {
                    if (rep.tipo != detail::JsonVal::Obj) continue;
                    const std::string fullName = rep.str("full_name");
                    if (fullName.empty()) continue;
                    const std::wstring wFullName = detail::daUtf8(fullName);
                    const std::wstring runsPath = L"/repos/" + wFullName + L"/actions/runs?per_page=3";
                    const HttpResp rRuns = httpRequest(hConn, L"GET", runsPath, auth.token, "", "runs_" + fullName);
                    trackResp(rRuns);
                    detail::JsonVal jRuns;
                    if (!rRuns.ok || !detail::parseJson(rRuns.body, jRuns)) continue;
                    const detail::JsonVal* runs = jRuns.get("workflow_runs");
                    if (!runs || runs->tipo != detail::JsonVal::Arr) continue;
                    for (const auto& run : runs->arr) {
                        if (run.tipo != detail::JsonVal::Obj) continue;
                        CorsaCI c;
                        c.id = (ULONGLONG)run.num("id", 0.0);
                        c.repo = wFullName;
                        c.workflow = run.wstr("name");
                        if (c.workflow.empty()) c.workflow = run.wstr("display_title");
                        c.ramo = run.wstr("head_branch");
                        c.messaggio = run.wstr("display_title");
                        c.url = run.wstr("html_url");
                        c.aggiornato = run.wstr("updated_at");
                        c.esito = detail::parseEsitoCI(run.str("status"), run.str("conclusion"));
                        nuovo.actions.push_back(std::move(c));
                    }
                }
                std::sort(nuovo.actions.begin(), nuovo.actions.end(), [](const CorsaCI& a, const CorsaCI& b) {
                    return a.aggiornato > b.aggiornato;
                });
                if (nuovo.actions.size() > 12) nuovo.actions.resize(12);
            }
        }

        // 5. Heatmap contributi (GraphQL con token, fallback /events/public in SoloUtente)
        if (!auth.token.empty()) {
            const std::string loginUtf8 = detail::jsonEscape(detail::aUtf8(nuovo.utente));
            const std::string gql =
                "{\"query\":\"query($login:String!){user(login:$login){contributionsCollection{contributionCalendar{"
                "totalContributions weeks{contributionDays{date contributionCount contributionLevel}}}}}}\","
                "\"variables\":{\"login\":\"" + loginUtf8 + "\"}}";
            const HttpResp rGql = httpRequest(hConn, L"POST", L"/graphql", auth.token, gql, "");
            trackResp(rGql);
            detail::JsonVal jGql;
            if (rGql.ok && detail::parseJson(rGql.body, jGql)) {
                const detail::JsonVal* cal = nullptr;
                if (const auto* d = jGql.get("data"))
                    if (const auto* u = d->get("user"))
                        if (const auto* cc = u->get("contributionsCollection"))
                            cal = cc->get("contributionCalendar");
                if (cal) {
                    nuovo.totaleContributi = cal->integer("totalContributions");
                    std::vector<GiornoContributi> allDays;
                    if (const auto* weeks = cal->get("weeks"); weeks && weeks->tipo == detail::JsonVal::Arr) {
                        for (const auto& w : weeks->arr) {
                            const auto* days = w.get("contributionDays");
                            if (!days || days->tipo != detail::JsonVal::Arr) continue;
                            for (const auto& day : days->arr) {
                                GiornoContributi g;
                                g.data = day.wstr("date");
                                g.conteggio = day.integer("contributionCount");
                                g.livello = detail::parseLivelloContributi(day.str("contributionLevel"));
                                allDays.push_back(std::move(g));
                            }
                        }
                    }
                    if (allDays.size() > 84) {
                        nuovo.heatmap.assign(allDays.end() - 84, allDays.end());
                    } else {
                        nuovo.heatmap = std::move(allDays);
                    }
                    calcolaStreakECommitOggi(nuovo);
                }
            }
        } else {
            const std::wstring evPath = L"/users/" + loginEnc + L"/events/public?per_page=100";
            const HttpResp rEv = httpRequest(hConn, L"GET", evPath, "", "", "events_public");
            trackResp(rEv);
            const std::vector<std::wstring> days84 = detail::ultimi84Giorni();
            std::map<std::wstring, int> counts;
            detail::JsonVal jEv;
            if (rEv.ok && detail::parseJson(rEv.body, jEv) && jEv.tipo == detail::JsonVal::Arr) {
                for (const auto& ev : jEv.arr) {
                    const std::string created = ev.str("created_at");
                    if (created.size() < 10) continue;
                    const std::wstring date = detail::daUtf8(created.substr(0, 10));
                    int add = 1;
                    if (ev.str("type") == "PushEvent") {
                        if (const auto* pay = ev.get("payload")) {
                            const int sz = pay->integer("size", 1);
                            if (sz > 0) add = sz;
                        }
                    }
                    counts[date] += add;
                }
            }
            int tot = 0;
            for (const auto& d : days84) {
                const int c = counts[d];
                tot += c;
                int lvl = 0;
                if (c >= 10) lvl = 4;
                else if (c >= 5) lvl = 3;
                else if (c >= 2) lvl = 2;
                else if (c >= 1) lvl = 1;
                nuovo.heatmap.push_back(GiornoContributi{ d, c, lvl });
            }
            nuovo.totaleContributi = tot;
            calcolaStreakECommitOggi(nuovo);
        }

        WinHttpCloseHandle(hConn);
        WinHttpCloseHandle(hSess);

        if ((nuovo.ultimoStatusHttp == 403 || nuovo.ultimoStatusHttp == 429) && nuovo.rateLimitRimanente == 0) {
            nuovo.stato = Stato::RateLimit;
        } else {
            nuovo.stato = Stato::Pronto;
        }
        nuovo.ultimoAggiornamentoMs = GetTickCount64();
    }

    static DWORD WINAPI workerProc(LPVOID p) {
        Monitor* me = static_cast<Monitor*>(p);
        const HANDLE handles[2] = { me->evStop, me->evSveglia };
        for (;;) {
            if (WaitForSingleObject(me->evStop, 0) == WAIT_OBJECT_0) break;

            Riepilogo nuovo;
            me->scaricaTutto(nuovo);

            HWND hwnd = nullptr;
            UINT msg = 0;
            EnterCriticalSection(&me->cs);
            // Preserva dati precedenti se rate-limited o errore transitorio ma c'erano gia' dati
            if (nuovo.stato == Stato::RateLimit || nuovo.stato == Stato::Errore) {
                const Stato sErr = nuovo.stato;
                const std::wstring err = nuovo.errore;
                const int http = nuovo.ultimoStatusHttp;
                const int rem = nuovo.rateLimitRimanente;
                if (!me->dati.utente.empty()) {
                    nuovo = me->dati;
                    nuovo.stato = sErr;
                    nuovo.errore = err;
                    nuovo.ultimoStatusHttp = http;
                    nuovo.rateLimitRimanente = rem;
                }
            }
            me->dati = std::move(nuovo);
            hwnd = me->finestra;
            msg = me->messaggio;
            LeaveCriticalSection(&me->cs);

            me->pronto = true;
            if (hwnd && msg) PostMessageW(hwnd, msg, 0, 0);

            const DWORD waitMs = (DWORD)me->intervalloSec.load() * 1000u;
            const DWORD w = WaitForMultipleObjects(2, handles, FALSE, waitMs);
            if (w == WAIT_OBJECT_0) break;
        }
        return 0;
    }
};

}  // namespace github
