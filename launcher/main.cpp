// Native Windows library and session supervisor. ROMs remain at their original paths.
#include "n64/cartridge.hpp"
#include <windows.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;
namespace {
using std::wstring;
enum Id { Add = 100, Library, Firmware, Clear, Account, Prepare, Play, Remove, Log };
struct Game {
    fs::path path;
    wstring detail;
    bool valid{};
};
struct App {
    HWND window{}, list{};
    HANDLE process{};
    fs::path root, cli, data, pif;
    std::vector<Game> games;
    wstring message;
    int action{};
    HFONT font{}, bold{}, title{};
    HBRUSH panel{};
    unsigned dpi{96};
    bool pt{};
} app;
constexpr COLORREF bg = RGB(14,18,29), surface = RGB(24,30,46), line = RGB(47,58,83);
constexpr COLORREF ink = RGB(243,247,255), muted = RGB(165,181,208), accent = RGB(104,224,191);
const wchar_t* tr(const wchar_t* pt, const wchar_t* en) { return app.pt ? pt : en; }
int px(int n) { return MulDiv(n, static_cast<int>(app.dpi), 96); }
wstring wide(const std::string& text) {
    int n = MultiByteToWideChar(CP_UTF8,0,text.c_str(),-1,nullptr,0);
    if (!n) return {};
    wstring value(n,0);
    MultiByteToWideChar(CP_UTF8,0,text.c_str(),-1,value.data(),n);
    value.pop_back();
    return value;
}
void fill(HDC dc, RECT r, COLORREF c) {
    SetDCBrushColor(dc,c);
    FillRect(dc,&r,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}
void text(HDC dc, RECT r, const wstring& s, HFONT font, COLORREF c, UINT align=DT_LEFT) {
    HGDIOBJ old=SelectObject(dc,font);
    SetBkMode(dc,TRANSPARENT);
    SetTextColor(dc,c);
    DrawTextW(dc,s.c_str(),-1,&r,align|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS|DT_NOPREFIX);
    SelectObject(dc,old);
}
void status(wstring s) {
    app.message=std::move(s);
    InvalidateRect(app.window,nullptr,FALSE);
}
int selection() { return static_cast<int>(SendMessageW(app.list,LB_GETCURSEL,0,0)); }
bool selected(int i) { return i>=0 && static_cast<size_t>(i)<app.games.size(); }
void controls() {
    const int i=selection();
    for (int id=Add;id<=Log;++id) {
        bool enable=!app.process;
#ifndef N64_ACHIEVEMENTS
        if (id==Account) enable=false;
#endif
        if (id==Remove) enable &= selected(i);
        if (id==Prepare || id==Play) enable &= selected(i) && app.games[i].valid;
        if (id==Clear) enable &= !app.pif.empty();
        if (id==Log) enable = fs::is_regular_file(app.data/L"session.log");
        EnableWindow(GetDlgItem(app.window,id),enable);
    }
    ShowWindow(app.list,app.games.empty()?SW_HIDE:SW_SHOWNA);
    InvalidateRect(app.window,nullptr,FALSE);
}
void save() {
    const auto pending=app.data/L"library.tmp";
    std::ofstream out(pending,std::ios::binary|std::ios::trunc);
    auto emit=[&](const fs::path& path){
        const auto bytes=path.u8string();
        out.write(reinterpret_cast<const char*>(bytes.data()),static_cast<std::streamsize>(bytes.size()));
        out.put('\n');
    };
    emit(app.pif);
    for (const auto& game:app.games) emit(game.path);
    out.close();
    if (!out || !MoveFileExW(pending.c_str(),(app.data/L"library.txt").c_str(),MOVEFILE_REPLACE_EXISTING))
        status(tr(L"Não foi possível salvar a biblioteca.", L"Could not save the library."));
}
void add(const fs::path& path,bool restore=false) {
    for (size_t i=0;i<app.games.size();++i)
        if (app.games[i].path==path) {
            SendMessageW(app.list,LB_SETCURSEL,i,0);
            return;
        }
    Game item{path,{},false};
    try {
        const auto rom=n64::inspect(path);
        item.valid=true;
        item.detail=wide(rom.region)+L"    ·    "+wide(rom.format)+L"    ·    Rev. "+std::to_wstring(rom.revision)
                    +L"    ·    "+std::to_wstring(rom.size/1048576)+L" MiB";
    } catch(const std::exception& e) {
        if (!restore) {status(wide(e.what()));return;}
        item.detail=tr(L"Arquivo indisponível ou inválido",L"Missing or invalid file");
    }
    app.games.push_back(std::move(item));
    const auto title=path.stem().wstring();
    const auto index=SendMessageW(app.list,LB_ADDSTRING,0,reinterpret_cast<LPARAM>(title.c_str()));
    SendMessageW(app.list,LB_SETCURSEL,index,0);
}
void choose(bool firmware) {
    std::vector<wchar_t> buffer(65536);
    OPENFILENAMEW dlg{sizeof(OPENFILENAMEW)};
    dlg.hwndOwner=app.window;
    dlg.lpstrFile=buffer.data();
    dlg.nMaxFile=static_cast<DWORD>(buffer.size());
    dlg.lpstrFilter=firmware ? L"PIF ROM\0*.bin;*.rom;*.pif\0\0" : L"Nintendo 64\0*.z64;*.v64;*.n64\0\0";
    dlg.Flags=OFN_EXPLORER|OFN_FILEMUSTEXIST|OFN_NOCHANGEDIR|(firmware ? 0:OFN_ALLOWMULTISELECT);
    if (!GetOpenFileNameW(&dlg)) return;
    const fs::path first(buffer.data());
    status(L"");
    if (firmware) {
        std::error_code ec;
        if (fs::file_size(first,ec)!=1984) {status(tr(L"PIF inválida. Esperados 1.984 bytes.",L"Expected a 1,984-byte PIF ROM."));return;}
        app.pif=first;
    } else {
        const auto* p=buffer.data()+first.native().size()+1;
        if (!*p) add(first);
        else while (*p) { add(first/p); p+=wcslen(p)+1; }
    }
    save();
    controls();
}
void launch(int id) {
    const int i=selection();
    if (app.process || (id!=Account && (!selected(i) || !app.games[i].valid))) return;
    const bool account=id==Account;
    if (!account && !fs::is_regular_file(app.games[i].path)) {
        status(tr(L"Cartucho indisponível.",L"Cartridge unavailable."));return;
    }
    wchar_t system[MAX_PATH]{};
    GetSystemDirectoryW(system,MAX_PATH);
    const auto program=account ? app.cli : fs::path(system)/L"cmd.exe";
    wstring cmd=account ? L"n64-native.exe achievements" : L"cmd.exe /d /s /c \"scripts\\devshell.cmd python scripts\\client.py\"";
    SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES),nullptr,TRUE};
    HANDLE log=CreateFileW((app.data/L"session.log").c_str(),GENERIC_WRITE,FILE_SHARE_READ,&sa,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if (log==INVALID_HANDLE_VALUE) {status(tr(L"Erro ao gravar o registro.",L"Cannot open log."));return;}
    HANDLE input=CreateFileW(L"NUL",GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,&sa,OPEN_EXISTING,0,nullptr);
    STARTUPINFOW start{};
    start.cb=sizeof(start);
    start.dwFlags=STARTF_USESTDHANDLES;
    start.hStdOutput=start.hStdError=log;
    start.hStdInput=input;
    PROCESS_INFORMATION pi{};
    // Only the fixed command above is parsed by the shell. Paths are passed as data.
    SetEnvironmentVariableW(L"N64_NATIVE_ACTION",id==Play ? L"run" : L"prepare");
    SetEnvironmentVariableW(L"N64_NATIVE_ROM",account ? nullptr : app.games[i].path.c_str());
    SetEnvironmentVariableW(L"N64_NATIVE_PIF",app.pif.empty()?nullptr:app.pif.c_str());
    const auto ok=CreateProcessW(program.c_str(),cmd.data(),nullptr,nullptr,TRUE,CREATE_NO_WINDOW,nullptr,
                                 app.root.c_str(),&start,&pi);
    CloseHandle(log);
    if (input!=INVALID_HANDLE_VALUE) CloseHandle(input);
    if (!ok) {status(tr(L"Falha ao abrir o programa.",L"Could not start the program."));return;}
    CloseHandle(pi.hThread);
    app.process=pi.hProcess;
    app.action=id;
    status(account ? tr(L"Conta do RetroAchievements",L"RetroAchievements account") :
           id==Play ? tr(L"Iniciando sessão…",L"Starting session…") : tr(L"Preparando cartucho…",L"Preparing cartridge…"));
    SetTimer(app.window,1,350,nullptr);
    controls();
}
void layout() {
    RECT r{};GetClientRect(app.window,&r);
    const int w=r.right, h=r.bottom;
    auto move=[&](int id,int x,int y,int width,int height) {
        MoveWindow(GetDlgItem(app.window,id),x,y,width,height,TRUE);
    };
    move(Add,w-px(196),px(26),px(164),px(40));
    move(Account,w-px(400),px(26),px(192),px(40));
    move(Library,px(32),px(125),w-px(64),h-px(310));
    move(Remove,w-px(176),h-px(170),px(144),px(34));
    move(Firmware,px(32),h-px(170),px(152),px(34));
    move(Clear,px(194),h-px(170),px(85),px(34));
    move(Prepare,w-px(342),h-px(72),px(146),px(44));
    move(Play,w-px(184),h-px(72),px(152),px(44));
    move(Log,px(32),h-px(71),px(126),px(42));
}
void paint(HDC dc) {
    RECT r{};GetClientRect(app.window,&r);
    fill(dc,r,bg);
    text(dc,{px(32),px(19),px(310),px(69)},L"N64  /  Native",app.title,ink);
    text(dc,{px(32),px(82),px(300),px(119)},tr(L"Biblioteca",L"Library"),app.bold,muted);
    text(dc,{px(306),px(82),r.right-px(32),px(119)},wide(N64_VERSION),app.font,muted,DT_RIGHT);
    if (app.games.empty())
        text(dc,{px(32),px(126),r.right-px(32),r.bottom-px(186)},
             tr(L"Importe cartuchos .z64, .n64 ou .v64 para começar.",L"Import .z64, .n64 or .v64 cartridges to begin."),
             app.font,muted,DT_CENTER);
    text(dc,{px(291),r.bottom-px(170),r.right-px(188),r.bottom-px(136)},
         app.pif.empty()?tr(L"PIF opcional",L"Optional PIF"):app.pif.filename().wstring(),app.font,muted);
    text(dc,{px(32),r.bottom-px(128),r.right-px(32),r.bottom-px(92)},app.message,app.font,accent);
    fill(dc,{px(32),r.bottom-px(88),r.right-px(32),r.bottom-px(87)},line);
}
LRESULT CALLBACK windowProc(HWND hwnd,UINT msg,WPARAM w,LPARAM l) {
    switch(msg) {
    case WM_CREATE: {
        app.window=hwnd;
        app.dpi=GetDpiForWindow(hwnd);
        auto font=[](int size,int weight){return CreateFontW(-px(size),0,0,0,weight,FALSE,FALSE,FALSE,
            DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Segoe UI");};
        app.font=font(15,400);app.bold=font(16,600);app.title=font(29,700);
        app.panel=CreateSolidBrush(surface);
        auto control=[&](int id,const wchar_t* label){
            const bool list=id==Library;
            return CreateWindowExW(0,list?L"LISTBOX":L"BUTTON",label,
                WS_CHILD|WS_VISIBLE|WS_TABSTOP|(list?(WS_VSCROLL|LBS_NOINTEGRALHEIGHT|LBS_OWNERDRAWFIXED|LBS_HASSTRINGS|LBS_NOTIFY):BS_OWNERDRAW),
                0,0,0,0,hwnd,reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),GetModuleHandleW(nullptr),nullptr);
        };
        control(Add,tr(L"+  Importar ROM",L"+  Import ROM"));
        app.list=control(Library,L"");
        control(Firmware,tr(L"Selecionar PIF",L"Choose PIF"));
        control(Clear,tr(L"Limpar",L"Clear"));
        control(Account,L"RetroAchievements");
        control(Prepare,tr(L"Preparar",L"Prepare"));
        control(Play,tr(L"Jogar",L"Play"));
        control(Remove,tr(L"Remover da lista",L"Remove from list"));
        control(Log,tr(L"Ver registro",L"View log"));
        return 0;
    }
    case WM_MEASUREITEM: reinterpret_cast<MEASUREITEMSTRUCT*>(l)->itemHeight=px(72);return TRUE;
    case WM_CTLCOLORLISTBOX:return reinterpret_cast<LRESULT>(app.panel);
    case WM_GETMINMAXINFO:reinterpret_cast<MINMAXINFO*>(l)->ptMinTrackSize={px(765),px(510)};return 0;
    case WM_SIZE:if(w!=SIZE_MINIMIZED)layout();return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps{};auto dc=BeginPaint(hwnd,&ps);paint(dc);EndPaint(hwnd,&ps);return 0;
    }
    case WM_DRAWITEM:{
        auto& d=*reinterpret_cast<DRAWITEMSTRUCT*>(l);
        auto r=d.rcItem;
        if (d.CtlID==Library) {
            if (d.itemID>=app.games.size())return TRUE;
            const auto& game=app.games[d.itemID];
            bool current=(d.itemState&ODS_SELECTED)!=0;
            fill(d.hDC,r,current?RGB(34,54,69):surface);
            if (current) fill(d.hDC,{r.left,r.top,r.left+px(4),r.bottom},accent);
            fill(d.hDC,{r.left,r.bottom-1,r.right,r.bottom},bg);
            r.left+=px(21);r.right-=px(16);
            text(d.hDC,{r.left,r.top+px(7),r.right,r.top+px(37)},game.path.stem().wstring(),app.bold,ink);
            text(d.hDC,{r.left,r.top+px(36),r.right,r.bottom-px(6)},game.detail,app.font,current?accent:muted);
        } else {
            wchar_t label[160]{};GetWindowTextW(d.hwndItem,label,160);
            bool disabled=(d.itemState&ODS_DISABLED)!=0;
            bool primary=d.CtlID==Play || d.CtlID==Add;
            fill(d.hDC,r,disabled?surface:(d.itemState&ODS_SELECTED)?RGB(85,145,155):primary?accent:line);
            text(d.hDC,r,label,app.bold,disabled?RGB(110,125,147):primary?bg:ink,DT_CENTER);
        }
        if(d.itemState&ODS_FOCUS) DrawFocusRect(d.hDC,&r);
        return TRUE;
    }
    case WM_TIMER: {
        if (!app.process || WaitForSingleObject(app.process,0)!=WAIT_OBJECT_0) return 0;
        DWORD code{};GetExitCodeProcess(app.process,&code);
        CloseHandle(app.process);app.process=nullptr;KillTimer(hwnd,1);
        status(code?tr(L"Não foi possível concluir. Consulte o registro.",L"Could not complete. Check the log."):
               app.action==Prepare?tr(L"Preparação concluída.",L"Preparation complete."):
               app.action==Play?tr(L"Sessão encerrada.",L"Session ended."):L"");
        controls();return 0;
    }
    case WM_COMMAND: {
        int id=LOWORD(w);
        if(id==Log){ShellExecuteW(hwnd,L"open",(app.data/L"session.log").c_str(),nullptr,nullptr,SW_SHOWNORMAL);return 0;}
        if(app.process)return 0;
        if(id==Library && HIWORD(w)==LBN_DBLCLK)id=Play;
        if(id==Play || id==Prepare || id==Account)launch(id);
        if(id==Add || id==Firmware)choose(id==Firmware);
        if(id==Clear){app.pif.clear();save();}
        if(id==Remove && selected(selection())){
            int i=selection();
            SendMessageW(app.list,LB_DELETESTRING,i,0);
            app.games.erase(app.games.begin()+i);
            if(!app.games.empty())SendMessageW(app.list,LB_SETCURSEL,std::min(i,static_cast<int>(app.games.size())-1),0);
            save();status(L"");
        }
        controls();return 0;
    }
    case WM_CLOSE:
        if (app.process) {status(tr(L"Encerre a sessão ou aguarde a conclusão.",L"Close the game or wait for the task to finish."));return 0;}
        DestroyWindow(hwnd);return 0;
    case WM_DESTROY:
        DeleteObject(app.font);DeleteObject(app.bold);DeleteObject(app.title);DeleteObject(app.panel);
        PostQuitMessage(0);return 0;
    }
    return DefWindowProcW(hwnd,msg,w,l);
}
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,PWSTR,int show) try {
    SetProcessDPIAware();
    app.pt=PRIMARYLANGID(GetUserDefaultUILanguage())==LANG_PORTUGUESE;
    wchar_t exe[32768]{};
    if(!GetModuleFileNameW(nullptr,exe,32768))return 1;
    app.root=fs::path(exe).parent_path();
    app.cli=app.root/L"n64-native.exe";
    if (!fs::exists(app.root/L"scripts/client.py") && app.root.filename()==L"release")
        app.root=app.root.parent_path().parent_path().parent_path();
    int argc=0;
    auto args=CommandLineToArgvW(GetCommandLineW(),&argc);
    const bool test=args && argc>=2 && wstring(args[1])==L"--self-test";
    PWSTR folder=nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData,0,nullptr,&folder))) return 1;
    app.data=fs::path(folder)/L"n64-native"/L"launcher";CoTaskMemFree(folder);
    if (!test) fs::create_directories(app.data);
    WNDCLASSW cls{};
    cls.lpfnWndProc=windowProc;cls.hInstance=instance;cls.lpszClassName=L"Native64Library";
    cls.hCursor=LoadCursorW(nullptr,IDC_ARROW);cls.hIcon=LoadIconW(nullptr,IDI_APPLICATION);
    RegisterClassW(&cls);
    app.dpi=GetDpiForSystem();
    auto hwnd=CreateWindowW(cls.lpszClassName,L"N64 Native",WS_OVERLAPPEDWINDOW|WS_CLIPCHILDREN,
        CW_USEDEFAULT,CW_USEDEFAULT,px(960),px(675),nullptr,nullptr,instance,nullptr);
    if (!hwnd || !app.list) return 2;
    BOOL dark=TRUE;DwmSetWindowAttribute(hwnd,20,&dark,sizeof(dark));
    if (!test) {
        std::ifstream in(app.data/L"library.txt",std::ios::binary);
        std::string value;
        if (std::getline(in,value)) app.pif=wide(value);
        while(std::getline(in,value))if (!value.empty())add(wide(value),true);
    }
    for(int i=test?2:1;i<argc;++i)add(fs::absolute(args[i]));
    if (args)LocalFree(args);
    controls();
    if (test) {
        const bool ok=fs::exists(app.cli) && fs::exists(app.root/L"scripts/client.py") &&
          fs::exists(app.root/L"scripts/devshell.cmd") && static_cast<int>(app.games.size())==argc-2 &&
          (IsWindowEnabled(GetDlgItem(hwnd,Play))!=FALSE)==(argc>2);
        DestroyWindow(hwnd);return ok?0:3;
    }
    if(argc>1)save();
    ShowWindow(hwnd,show);UpdateWindow(hwnd);
    MSG message{};
    while(GetMessageW(&message,nullptr,0,0)>0)
        if(!IsDialogMessageW(hwnd,&message)){TranslateMessage(&message);DispatchMessageW(&message);}
    return static_cast<int>(message.wParam);
} catch(const std::exception& ex) {
    MessageBoxW(nullptr,wide(ex.what()).c_str(),L"N64 Native",MB_ICONERROR);
    return 1;
}
