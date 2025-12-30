#define WINVER 0x0400
#define _WIN32_IE 0x0400

#include <windows.h>
#include <shellapi.h>
#include <stdio.h>

#ifndef NOTIFYICONDATA_V1_SIZE
// もし古いヘッダで未定義なら、Win95/NT4(IE4)相当のサイズ(ANSI)を仮定。
// MinGW.org の headers では通常定義されています。
#define NOTIFYICONDATA_V1_SIZE 88
#endif

#define APP_CLASSA "BattTray95Class"
#define APP_TITLEA "BattTray95"
#define WM_TRAYICON (WM_APP + 1)

#define IDT_UPDATE 1
#define IDM_EXIT 1001

static HINSTANCE g_hInst;
static HWND g_hWnd;
static UINT g_uTaskbarRestart; // Explorer再起動対策（Win95では基本来ないが害なし）
static HICON g_hIcon = NULL;
static NOTIFYICONDATAA g_nid;

static int g_tray_ready = 0;

static int clampi(int v, int lo, int hi) { return (v < lo) ? lo : (v > hi ? hi : v); }

static BYTE get_battery_percent(int *out_valid, int *out_ac)
{
    SYSTEM_POWER_STATUS sps;
    if (!GetSystemPowerStatus(&sps))
    {
        if (out_valid)
            *out_valid = 0;
        if (out_ac)
            *out_ac = 0;
        return 0;
    }
    if (out_valid)
        *out_valid = (sps.BatteryLifePercent != 255);
    if (out_ac)
        *out_ac = (sps.ACLineStatus == 1);
    return sps.BatteryLifePercent; // 0..100, 255=unknown
}

// 16x16 アイコンを自前で描く（背景を「透明色」マゼンタにして、後でマスク化）
static HICON make_percent_icon(int percent, int is_valid, int is_ac)
{
    const int W = 16, H = 16;
    const COLORREF KEY = RGB(255, 0, 255); // 透過キー色（マゼンタ）

    // 24bpp DIB Section を作る
    BITMAPINFO bi;
    ZeroMemory(&bi, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = W;
    bi.bmiHeader.biHeight = -H; // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 24;
    bi.bmiHeader.biCompression = BI_RGB;

    void *pBits = NULL;
    HDC hdc = GetDC(NULL);
    HBITMAP hbmColor = CreateDIBSection(hdc, &bi, DIB_RGB_COLORS, &pBits, NULL, 0);
    HDC mem = CreateCompatibleDC(hdc);
    HGDIOBJ oldBmp = SelectObject(mem, hbmColor);

    // 背景をキー色で塗る
    HBRUSH brKey = CreateSolidBrush(KEY);
    RECT rc = {0, 0, W, H};
    FillRect(mem, &rc, brKey);
    DeleteObject(brKey);

    // バッテリー外枠（シンプルな白枠）
    HPEN penW = CreatePen(PS_SOLID, 1, RGB(255, 255, 255));
    HGDIOBJ oldPen = SelectObject(mem, penW);
    HGDIOBJ oldBrush = SelectObject(mem, GetStockObject(NULL_BRUSH));

    Rectangle(mem, 1, 3, 14, 14);  // 外枠
    Rectangle(mem, 14, 6, 16, 11); // 端子っぽい突起

    // 中の残量バー（validなら割合で塗る）
    if (is_valid)
    {
        int p = clampi(percent, 0, 100);
        int barW = (p * 11) / 100; // 内側幅(最大11)
        if (barW < 1 && p > 0)
            barW = 1;
        HBRUSH brFill = CreateSolidBrush(is_ac ? RGB(0, 255, 0) : RGB(255, 255, 0)); // 充電中=緑、放電=黄（好みで）
        RECT rFill = {2, 4, 2 + barW, 13};
        FillRect(mem, &rFill, brFill);
        DeleteObject(brFill);
    }

    // 数字（2桁中心。100は"100"でギリ、unknownは"--"）
    char s[8];
    if (!is_valid)
    {
        lstrcpyA(s, "--");
    }
    else if (percent >= 100)
    {
        lstrcpyA(s, "F");
    }
    else
    {
        wsprintfA(s, "%d", percent);
    }

    // 文字は黒＋白縁っぽく見えるように簡易シャドウ
    SetBkMode(mem, TRANSPARENT);

    HFONT hf = CreateFontA(
        -9, 0, 0, 0, FW_BOLD, 0, 0, 0,
        ANSI_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
        DEFAULT_PITCH | FF_SWISS, "Arial");
    HGDIOBJ oldFont = SelectObject(mem, hf);

    RECT rt = {1, 0, 16, 16};
    // シャドウ（白）
    SetTextColor(mem, RGB(255, 255, 255));
    RECT rt2 = rt;
    OffsetRect(&rt2, 1, 1);
    DrawTextA(mem, s, -1, &rt2, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // 本体（黒）
    SetTextColor(mem, RGB(0, 0, 0));
    DrawTextA(mem, s, -1, &rt, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // 後片付け
    SelectObject(mem, oldFont);
    DeleteObject(hf);

    SelectObject(mem, oldBrush);
    SelectObject(mem, oldPen);
    DeleteObject(penW);

    // マスク生成：キー色の部分を透明(1)、それ以外を不透明(0)
    // 1bpp マスク用 DIB を作る
    BITMAPINFO bmiMask;
    ZeroMemory(&bmiMask, sizeof(bmiMask));
    bmiMask.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmiMask.bmiHeader.biWidth = W;
    bmiMask.bmiHeader.biHeight = H;
    bmiMask.bmiHeader.biPlanes = 1;
    bmiMask.bmiHeader.biBitCount = 1;
    bmiMask.bmiHeader.biCompression = BI_RGB;

    // CreateBitmapで1bppマスク（最初は全部0=不透明にしておく）
    HBITMAP hbmMask = CreateBitmap(W, H, 1, 1, NULL);

    // pBits(24bpp)を走査してマスクを書き換える
    // 1bppのビット操作が面倒なので、SetPixelでマスクDCに描いてしまう（16x16なので十分軽い）
    HDC dcMask = CreateCompatibleDC(hdc);
    HGDIOBJ oldMaskBmp = SelectObject(dcMask, hbmMask);

    // まず全部0（黒=不透明）
    PatBlt(dcMask, 0, 0, W, H, BLACKNESS);

    // 透明にしたいところを白(1)にする
    // 24bpp: 1行あたりは4byte境界にパディングされる
    int stride = ((W * 3 + 3) & ~3);
    BYTE *row = (BYTE *)pBits;
    for (int y = 0; y < H; y++)
    {
        BYTE *px = row + y * stride;
        for (int x = 0; x < W; x++)
        {
            BYTE b = px[x * 3 + 0];
            BYTE g = px[x * 3 + 1];
            BYTE r = px[x * 3 + 2];
            if (r == 255 && g == 0 && b == 255)
            {
                SetPixel(dcMask, x, y, RGB(255, 255, 255)); // 1=透明
            }
        }
    }

    // ICON作成
    ICONINFO ii;
    ZeroMemory(&ii, sizeof(ii));
    ii.fIcon = TRUE;
    ii.hbmColor = hbmColor;
    ii.hbmMask = hbmMask;
    HICON hIcon = CreateIconIndirect(&ii);

    // 後始末（CreateIconIndirectはビットマップを複製しない実装もあるので、
    // 基本は「作った後にDeleteしてもOK」な設計だけど、古い環境差がある。
    // Win95互換を優先して、ここではビットマップは破棄し、アイコンだけ保持する方針。
    SelectObject(mem, oldBmp);
    DeleteDC(mem);

    SelectObject(dcMask, oldMaskBmp);
    DeleteDC(dcMask);

    ReleaseDC(NULL, hdc);

    DeleteObject(hbmColor);
    DeleteObject(hbmMask);

    return hIcon;
}

static void tray_add_or_update(int force_add)
{
    int valid = 0, ac = 0;
    BYTE pct = get_battery_percent(&valid, &ac);

    // 古いアイコン破棄
    if (g_hIcon)
    {
        DestroyIcon(g_hIcon);
        g_hIcon = NULL;
    }
    g_hIcon = make_percent_icon((int)pct, valid, ac);

    char tip[64];
    if (!valid)
    {
        lstrcpyA(tip, "Battery: unknown");
    }
    else
    {
        wsprintfA(tip, "Battery: %d%% %s", (int)pct, ac ? "(AC)" : "");
    }

    ZeroMemory(&g_nid, sizeof(g_nid));
    g_nid.cbSize = NOTIFYICONDATA_V1_SIZE; // Win95互換の肝
    g_nid.hWnd = g_hWnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAYICON;
    g_nid.hIcon = g_hIcon;
    lstrcpynA(g_nid.szTip, tip, sizeof(g_nid.szTip));

    if (force_add)
    {
        Shell_NotifyIconA(NIM_ADD, &g_nid);
    }
    else
    {
        // まず更新、失敗したら追加し直し
        if (!Shell_NotifyIconA(NIM_MODIFY, &g_nid))
        {
            Shell_NotifyIconA(NIM_ADD, &g_nid);
        }
    }
}

static void tray_delete(void)
{
    NOTIFYICONDATAA nid;
    ZeroMemory(&nid, sizeof(nid));
    nid.cbSize = NOTIFYICONDATA_V1_SIZE;
    nid.hWnd = g_hWnd;
    nid.uID = 1;
    Shell_NotifyIconA(NIM_DELETE, &nid);

    if (g_hIcon)
    {
        DestroyIcon(g_hIcon);
        g_hIcon = NULL;
    }
}

static void show_menu(HWND hwnd)
{
    POINT pt;
    GetCursorPos(&pt);

    HMENU hMenu = CreatePopupMenu();
    AppendMenuA(hMenu, MF_STRING, IDM_EXIT, "Exit");

    // これをやらないとメニューがすぐ閉じることがある
    SetForegroundWindow(hwnd);
    TrackPopupMenu(hMenu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, NULL);
    DestroyMenu(hMenu);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg)
    {
    case WM_CREATE:
        g_uTaskbarRestart = RegisterWindowMessageA("TaskbarCreated");

        g_tray_ready = 0;
        SetTimer(hwnd, 2, 500, NULL); // 起動直後用：まず0.5秒待つ
        // 30秒更新タイマーは「定着後」に開始する
        return 0;

    case WM_TIMER:
    if (wParam == 2) {
        // Explorerが落ち着くまで短周期で「確実に載るまで」叩く
        tray_add_or_update(1); // まずはADDを試す

        // ここで「載ったか」を厳密に判定するAPIは弱いので、
        // 次のMODIFYが成功したら定着扱いにするのが実用的。
        // tray_add_or_update(0) は MODIFY→失敗ならADD をするので、
        // これを呼んで Shell_NotifyIconA の戻り値を見たい。
        // なので tray_add_or_update を少し改造して戻り値を返すのが一番。
        // まずは簡易に「数回リトライしたら定着」でもかなり改善する。

        static int tries = 0;
        tries++;

        // だいたい数秒で安定するので、5回(約5秒)で本番タイマーへ
        if (tries >= 5) {
            KillTimer(hwnd, 2);
            SetTimer(hwnd, IDT_UPDATE, 20000, NULL); // 本番30秒更新
            g_tray_ready = 1;
        } else {
            // 1秒後にまた試す
            SetTimer(hwnd, 2, 1000, NULL);
        }
        return 0;
    }

    if (wParam == IDT_UPDATE) {
        tray_add_or_update(0);
        return 0;
    }
    return 0;


    case WM_POWERBROADCAST:
        // 電源状態変化で即更新（Win95でも飛ぶ環境はある）
        tray_add_or_update(0);
        return TRUE;

    default:
        if (msg == g_uTaskbarRestart)
        {
            // Explorer再起動時は再追加
            tray_add_or_update(1);
            return 0;
        }
        break;
    }

    if (msg == WM_TRAYICON)
    {
        // lParam: マウスメッセージ
        if (lParam == WM_RBUTTONUP)
        {
            show_menu(hwnd);
            return 0;
        }
        else if (lParam == WM_LBUTTONDBLCLK)
        {
            // ダブルクリックで即更新（好み）
            tray_add_or_update(0);
            return 0;
        }
    }

    switch (msg)
    {
    case WM_COMMAND:
        if (LOWORD(wParam) == IDM_EXIT)
        {
            DestroyWindow(hwnd);
            return 0;
        }
        break;

    case WM_DESTROY:
        KillTimer(hwnd, IDT_UPDATE);
        tray_delete();
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcA(hwnd, msg, wParam, lParam);
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPSTR lpCmdLine, int nShowCmd)
{
    (void)hPrev;
    (void)lpCmdLine;
    (void)nShowCmd;
    g_hInst = hInst;

    WNDCLASSA wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = APP_CLASSA;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);

    if (!RegisterClassA(&wc))
        return 0;

    // 表示しない隠しウィンドウ
    g_hWnd = CreateWindowExA(
        0, APP_CLASSA, APP_TITLEA,
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 200, 100,
        NULL, NULL, hInst, NULL);

    if (!g_hWnd)
        return 0;

    MSG msg;
    while (GetMessageA(&msg, NULL, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    return (int)msg.wParam;
}
