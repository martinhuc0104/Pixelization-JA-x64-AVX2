// =============================================================================
// Temat projektu:      Pikselizacja obrazu (Image Pixelization)
// Opis algorytmu:      Glowna aplikacja okienkowa GUI (Win32 API) zarzadzajaca
//                      wczytywaniem plikow 24-bit BMP (calosciowo przez fread),
//                      dynamicznym ladowaniem bibliotek DLL (LoadLibrary),
//                      zrownowazonym podzialem pracy na 1-64 watki robocze
//                      oraz precyzyjnym pomiarem czasu (srednia z 5 wywolan).
// Data wykonania:      Semestr zimowy, Rok akademicki 2026/2027
// Autor:               Martin Huc
// Wersja programu:     1.2
// Historia zmian:
//   v1.0 - Interfejs graficzny Win32, obsluga plikow BMP i podglad obrazu
//   v1.1 - Obsluga wielowatkowosci (1-64) i dynamicznego przelaczania DLL w locie
//   v1.2 - Dodanie automatycznego benchmarku CSV dla raportu koncowego
// =============================================================================

#ifndef UNICODE
#define UNICODE
#endif
#define _CRT_SECURE_NO_WARNINGS

#include <windows.h>
#include <commdlg.h>
#include <commctrl.h>
#include <cstdio>
#include <cstdint>
#include <vector>
#include <string>
#include <thread>
#include <chrono>
#include <algorithm>

#pragma comment(lib, "comctl32.lib")

// Typ wskaznika na funkcje eksportowana z bibliotek DLL (C++ oraz ASM)
typedef void(__stdcall* PixelizeFuncPtr)(
    const uint8_t* srcPtr,
    uint8_t* dstPtr,
    int width,
    int stride,
    int startY,
    int endY,
    int blockN);

// Identyfikatory kontrolek interfejsu uzytkownika
#define IDC_BTN_LOAD        101
#define IDC_BTN_SAVE        102
#define IDC_RADIO_CPP       103
#define IDC_RADIO_ASM       104
#define IDC_CMB_THREADS     105
#define IDC_EDIT_THREADS    106
#define IDC_EDIT_BLOCK      107
#define IDC_BTN_RUN         108
#define IDC_BTN_BENCH       109
#define IDC_PROGRESS        110
#define IDC_LBL_STATUS      111
#define IDC_LBL_TIME        112
#define IDC_LBL_INFO        113

// Struktura przechowujaca wczytany obraz BMP w pamieci
struct BmpImage {
    BITMAPFILEHEADER fileHeader{};
    BITMAPINFOHEADER infoHeader{};
    int width = 0;
    int height = 0;
    int stride = 0;
    std::vector<uint8_t> srcPixels;
    std::vector<uint8_t> dstPixels;
    bool loaded = false;
} g_img;

// Uchwyty kontrolek okna glownego
HWND hBtnLoad, hBtnSave, hRadioCpp, hRadioAsm, hCmbThreads, hEditThreads, hEditBlock;
HWND hBtnRun, hBtnBench, hProgress, hLblStatus, hLblTime, hLblInfo;
HFONT hAppFont = nullptr;

// =============================================================================
// Nazwa procedury:     GetExecutableDir
// Opis procedury:      Zwraca sciezke katalogu, w ktorym znajduje sie plik .exe,
//                      aby ladowac pliki DLL bez wpisywania sciezek na sztywno.
// =============================================================================
std::wstring GetExecutableDir() {
    wchar_t buf[MAX_PATH];
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring path(buf);
    size_t pos = path.find_last_of(L"\\/");
    return (pos != std::wstring::npos) ? path.substr(0, pos + 1) : L"";
}

// =============================================================================
// Nazwa procedury:     LoadBmpFile
// Opis procedury:      Wczytuje plik 24-bit BMP calosciowo przez fread() wraz
//                      z walidacja naglowkow i wyznaczeniem wyrownania Stride.
// =============================================================================
bool LoadBmpFile(const std::wstring& path, std::wstring& errMsg) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) {
        errMsg = L"Nie mozna otworzyc wybranego pliku!";
        return false;
    }

    BITMAPFILEHEADER fh{};
    BITMAPINFOHEADER ih{};
    if (fread(&fh, sizeof(fh), 1, f) != 1 || fread(&ih, sizeof(ih), 1, f) != 1) {
        fclose(f);
        errMsg = L"Uszkodzony naglowek pliku BMP!";
        return false;
    }

    // Walidacja poprawnosci danych wejsciowych
    if (fh.bfType != 0x4D42) {
        fclose(f);
        errMsg = L"Wybrany plik nie jest prawidlowym plikiem BMP (brak sygnatury BM)!";
        return false;
    }
    if (ih.biBitCount != 24 || ih.biCompression != BI_RGB) {
        fclose(f);
        errMsg = L"Program wymaga nieskompresowanego obrazu 24-bitowego BMP (BGR)!";
        return false;
    }

    int w = ih.biWidth;
    int h = std::abs(ih.biHeight);
    if (w <= 0 || h <= 0) {
        fclose(f);
        errMsg = L"Nieprawidlowe wymiary obrazu!";
        return false;
    }

    // Wyrownanie wiersza BMP do wielokrotnosci 4 bajtow: ((W * 3 + 3) & ~3)
    int stride = ((w * 3 + 3) & ~3);
    size_t dataSize = static_cast<size_t>(stride) * h;

    std::vector<uint8_t> buffer(dataSize);
    fseek(f, fh.bfOffBits, SEEK_SET);
    size_t readBytes = fread(buffer.data(), 1, dataSize, f);
    fclose(f);

    if (readBytes != dataSize) {
        errMsg = L"Plik BMP jest niekompletny (odczytano mniej danych niz wynika z wymiarow)!";
        return false;
    }

    g_img.fileHeader = fh;
    g_img.infoHeader = ih;
    g_img.width = w;
    g_img.height = h;
    g_img.stride = stride;
    g_img.srcPixels = std::move(buffer);
    g_img.dstPixels = g_img.srcPixels;
    g_img.loaded = true;
    return true;
}

// =============================================================================
// Nazwa procedury:     SaveBmpFile
// Opis procedury:      Zapisuje przetworzony bufor wyjsciowy BGR do pliku BMP.
// =============================================================================
bool SaveBmpFile(const std::wstring& path) {
    if (!g_img.loaded) return false;
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return false;

    BITMAPFILEHEADER fh = g_img.fileHeader;
    BITMAPINFOHEADER ih = g_img.infoHeader;
    fh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    fh.bfSize = fh.bfOffBits + static_cast<DWORD>(g_img.dstPixels.size());
    ih.biSizeImage = static_cast<DWORD>(g_img.dstPixels.size());

    fwrite(&fh, sizeof(fh), 1, f);
    fwrite(&ih, sizeof(ih), 1, f);
    fwrite(g_img.dstPixels.data(), 1, g_img.dstPixels.size(), f);
    fclose(f);
    return true;
}

// =============================================================================
// Nazwa procedury:     ExecutePixelizationSinglePass
// Opis procedury:      Dzieli obraz zrownowazonie na zadana liczbe watkow (1..64)
//                      wzdluz granic blokow N i mierzy czas pojedynczego przejscia.
// =============================================================================
double ExecutePixelizationSinglePass(PixelizeFuncPtr func, int numThreads, int blockN) {
    int totalBlockRows = (g_img.height + blockN - 1) / blockN;
    int activeThreads = (std::min)(numThreads, (std::max)(1, totalBlockRows));

    int baseBlocksPerThread = totalBlockRows / activeThreads;
    int remainderBlocks = totalBlockRows % activeThreads;

    std::vector<std::thread> workers;
    workers.reserve(activeThreads);

    auto t0 = std::chrono::high_resolution_clock::now();

    int currentBlockRow = 0;
    for (int t = 0; t < activeThreads; ++t) {
        int blocksForThisThread = baseBlocksPerThread + (t < remainderBlocks ? 1 : 0);
        int startY = currentBlockRow * blockN;
        int endY = (std::min)((currentBlockRow + blocksForThisThread) * blockN, g_img.height);
        currentBlockRow += blocksForThisThread;

        workers.emplace_back(func,
            g_img.srcPixels.data(),
            g_img.dstPixels.data(),
            g_img.width,
            g_img.stride,
            startY,
            endY,
            blockN);
    }

    for (auto& th : workers) {
        if (th.joinable()) th.join();
    }

    auto t1 = std::chrono::high_resolution_clock::now();
    std::chrono::duration<double, std::milli> ms = t1 - t0;
    return ms.count();
}

// =============================================================================
// Nazwa procedury:     RunSelectedAlgorithm
// Opis procedury:      Dynamicznie laduje wybrana biblioteke DLL (C++ lub ASM),
//                      wykonuje 5 wywolan pomiarowych i wyswietla sredni czas.
// =============================================================================
void RunSelectedAlgorithm(HWND hWnd) {
    if (!g_img.loaded) {
        MessageBoxW(hWnd, L"Najpierw wczytaj prawidlowy obraz 24-bit BMP!", L"Brak danych wejsciowych", MB_ICONWARNING);
        return;
    }

    wchar_t buf[64];
    GetWindowTextW(hEditThreads, buf, 64);
    int numThreads = _wtoi(buf);
    if (numThreads < 1 || numThreads > 64) {
        MessageBoxW(hWnd, L"Liczba watkow musi miescic sie w przedziale od 1 do 64!", L"Blad parametru", MB_ICONERROR);
        return;
    }

    GetWindowTextW(hEditBlock, buf, 64);
    int blockN = _wtoi(buf);
    if (blockN < 2 || blockN > 250) {
        MessageBoxW(hWnd, L"Rozmiar bloku pikselizacji N musi miescic sie w przedziale od 2 do 250!", L"Blad parametru", MB_ICONERROR);
        return;
    }

    bool useAsm = (SendMessageW(hRadioAsm, BM_GETCHECK, 0, 0) == BST_CHECKED);
    std::wstring dllPath = GetExecutableDir() + (useAsm ? L"PixelizationASM.dll" : L"PixelizationCPP.dll");
    const char* funcName = useAsm ? "PixelizeBlockRangeASM" : "PixelizeBlockRangeCPP";

    // Dynamiczne ladowanie wybranej biblioteki DLL w trakcie dzialania programu
    HMODULE hDll = LoadLibraryW(dllPath.c_str());
    if (!hDll) {
        std::wstring msg = L"Nie udalo sie zaladowac biblioteki:\n" + dllPath;
        MessageBoxW(hWnd, msg.c_str(), L"Blad LoadLibrary", MB_ICONERROR);
        return;
    }

    auto func = reinterpret_cast<PixelizeFuncPtr>(GetProcAddress(hDll, funcName));
    if (!func) {
        FreeLibrary(hDll);
        MessageBoxW(hWnd, L"Nie znaleziono funkcji eksportowanej w bibliotece DLL!", L"Blad GetProcAddress", MB_ICONERROR);
        return;
    }

    SendMessageW(hProgress, PBM_SETRANGE, 0, MAKELPARAM(0, 5));
    SendMessageW(hProgress, PBM_SETPOS, 0, 0);
    SetWindowTextW(hLblStatus, L"Status: Trwa przetwarzanie (5 prob pomiarowych)...");
    UpdateWindow(hWnd);

    double totalMs = 0.0;
    for (int i = 0; i < 5; ++i) {
        totalMs += ExecutePixelizationSinglePass(func, numThreads, blockN);
        SendMessageW(hProgress, PBM_SETPOS, i + 1, 0);
    }

    FreeLibrary(hDll); // Zwolnienie biblioteki DLL po zakonczeniu obliczen

    double avgMs = totalMs / 5.0;
    wchar_t timeStr[256];
    swprintf_s(timeStr, L"Sredni czas wykonania (z 5 wywolan) [%s | %d watkow | blok %dx%d]:   %.3f ms",
        useAsm ? L"ASM x64 AVX2" : L"C++ High-Level", numThreads, blockN, blockN, avgMs);
    SetWindowTextW(hLblTime, timeStr);
    SetWindowTextW(hLblStatus, L"Status: Zakonczono pomyslnie. Mozesz zapisac obraz lub zmienic biblioteke w locie.");

    InvalidateRect(hWnd, nullptr, FALSE);
}

// =============================================================================
// Nazwa procedury:     RunFullBenchmarkCSV
// Opis procedury:      Automatycznie wykonuje pomiary dla 1, 2, 4, 8, 16, 32 i 64
//                      watkow dla obu bibliotek (C++ i ASM) i zapisuje plik CSV.
// =============================================================================
void RunFullBenchmarkCSV(HWND hWnd) {
    if (!g_img.loaded) {
        MessageBoxW(hWnd, L"Najpierw wczytaj obraz BMP do przetestowania!", L"Uwaga", MB_ICONWARNING);
        return;
    }

    wchar_t buf[64];
    GetWindowTextW(hEditBlock, buf, 64);
    int blockN = _wtoi(buf);
    if (blockN < 2) blockN = 2;
    if (blockN > 250) blockN = 250;

    std::wstring cppPath = GetExecutableDir() + L"PixelizationCPP.dll";
    std::wstring asmPath = GetExecutableDir() + L"PixelizationASM.dll";

    HMODULE hCpp = LoadLibraryW(cppPath.c_str());
    HMODULE hAsm = LoadLibraryW(asmPath.c_str());
    if (!hCpp || !hAsm) {
        if (hCpp) FreeLibrary(hCpp);
        if (hAsm) FreeLibrary(hAsm);
        MessageBoxW(hWnd, L"Brak plikow PixelizationCPP.dll lub PixelizationASM.dll w folderze programu!", L"Blad", MB_ICONERROR);
        return;
    }

    auto fnCpp = reinterpret_cast<PixelizeFuncPtr>(GetProcAddress(hCpp, "PixelizeBlockRangeCPP"));
    auto fnAsm = reinterpret_cast<PixelizeFuncPtr>(GetProcAddress(hAsm, "PixelizeBlockRangeASM"));

    const int threadCounts[7] = { 1, 2, 4, 8, 16, 32, 64 };
    std::wstring csvPath = GetExecutableDir() + L"wyniki_pomiarow.csv";
    FILE* f = _wfopen(csvPath.c_str(), L"w");

    if (f) {
        fprintf(f, "Rozmiar_Obrazu;Blok_N;Watki;Czas_CPP_ms;Czas_ASM_ms;Przyspieszenie_x\n");
    }

    SendMessageW(hProgress, PBM_SETRANGE, 0, MAKELPARAM(0, 14));
    int step = 0;

    for (int th : threadCounts) {
        double sumCpp = 0.0, sumAsm = 0.0;
        for (int i = 0; i < 5; ++i) sumCpp += ExecutePixelizationSinglePass(fnCpp, th, blockN);
        SendMessageW(hProgress, PBM_SETPOS, ++step, 0);

        for (int i = 0; i < 5; ++i) sumAsm += ExecutePixelizationSinglePass(fnAsm, th, blockN);
        SendMessageW(hProgress, PBM_SETPOS, ++step, 0);

        double avgCpp = sumCpp / 5.0;
        double avgAsm = sumAsm / 5.0;
        double speedup = (avgAsm > 0.0) ? (avgCpp / avgAsm) : 1.0;

        if (f) {
            fprintf(f, "%dx%d;%d;%d;%.4f;%.4f;%.2f\n",
                g_img.width, g_img.height, blockN, th, avgCpp, avgAsm, speedup);
        }
    }

    if (f) fclose(f);
    FreeLibrary(hCpp);
    FreeLibrary(hAsm);

    InvalidateRect(hWnd, nullptr, FALSE);
    std::wstring msg = L"Pelny benchmark (1, 2, 4, 8, 16, 32, 64 watkow x 5 wywolan) zakonczony!\nWyniki zapisano w pliku:\n" + csvPath;
    SetWindowTextW(hLblStatus, L"Status: Zapisano wyniki benchmarku do wyniki_pomiarow.csv.");
    MessageBoxW(hWnd, msg.c_str(), L"Benchmark gotowy", MB_ICONINFORMATION);
}

// =============================================================================
// Nazwa procedury:     WndProc
// Opis procedury:      Glowna procedura obslugi komunikatow okna Win32 GUI.
// =============================================================================
LRESULT CALLBACK WndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_CREATE: {
        INITCOMMONCONTROLSEX icex{ sizeof(INITCOMMONCONTROLSEX), ICC_PROGRESS_CLASS };
        InitCommonControlsEx(&icex);

        hAppFont = CreateFontW(16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

        // Górny panel sterowania
        hBtnLoad = CreateWindowW(L"BUTTON", L"1. Wczytaj BMP...", WS_VISIBLE | WS_CHILD | BS_PUSHBUTTON,
            15, 15, 135, 32, hWnd, (HMENU)IDC_BTN_LOAD, nullptr, nullptr);
        hBtnSave = CreateWindowW(L"BUTTON", L"Zapisz wynik BMP...", WS_VISIBLE | WS_CHILD | BS_PUSHBUTTON,
            160, 15, 145, 32, hWnd, (HMENU)IDC_BTN_SAVE, nullptr, nullptr);

        CreateWindowW(L"STATIC", L"Biblioteka DLL:", WS_VISIBLE | WS_CHILD,
            325, 22, 95, 20, hWnd, nullptr, nullptr, nullptr);
        hRadioCpp = CreateWindowW(L"BUTTON", L"C++ (High-Level)", WS_VISIBLE | WS_CHILD | BS_AUTORADIOBUTTON | WS_GROUP,
            420, 20, 130, 22, hWnd, (HMENU)IDC_RADIO_CPP, nullptr, nullptr);
        hRadioAsm = CreateWindowW(L"BUTTON", L"ASM x64 (AVX2)", WS_VISIBLE | WS_CHILD | BS_AUTORADIOBUTTON,
            555, 20, 130, 22, hWnd, (HMENU)IDC_RADIO_ASM, nullptr, nullptr);
        SendMessageW(hRadioAsm, BM_SETCHECK, BST_CHECKED, 0);

        // Wykrycie i ustawienie domyslnej liczby watkow odpowiadajacej procesorom logicznym
        unsigned int logicalCores = std::thread::hardware_concurrency();
        if (logicalCores < 1) logicalCores = 4;
        if (logicalCores > 64) logicalCores = 64;

        CreateWindowW(L"STATIC", L"Wątki (1-64):", WS_VISIBLE | WS_CHILD,
            15, 62, 85, 20, hWnd, nullptr, nullptr, nullptr);
        hEditThreads = CreateWindowW(L"EDIT", L"", WS_VISIBLE | WS_CHILD | WS_BORDER | ES_NUMBER | ES_CENTER,
            105, 59, 45, 24, hWnd, (HMENU)IDC_EDIT_THREADS, nullptr, nullptr);
        wchar_t thBuf[16];
        swprintf_s(thBuf, L"%u", logicalCores);
        SetWindowTextW(hEditThreads, thBuf);

        hCmbThreads = CreateWindowW(L"COMBOBOX", L"", WS_VISIBLE | WS_CHILD | CBS_DROPDOWNLIST,
            155, 58, 70, 200, hWnd, (HMENU)IDC_CMB_THREADS, nullptr, nullptr);
        const wchar_t* presets[] = { L"1", L"2", L"4", L"8", L"16", L"32", L"64" };
        for (auto p : presets) SendMessageW(hCmbThreads, CB_ADDSTRING, 0, (LPARAM)p);

        CreateWindowW(L"STATIC", L"Rozmiar bloku N:", WS_VISIBLE | WS_CHILD,
            245, 62, 110, 20, hWnd, nullptr, nullptr, nullptr);
        hEditBlock = CreateWindowW(L"EDIT", L"16", WS_VISIBLE | WS_CHILD | WS_BORDER | ES_NUMBER | ES_CENTER,
            355, 59, 50, 24, hWnd, (HMENU)IDC_EDIT_BLOCK, nullptr, nullptr);

        hBtnRun = CreateWindowW(L"BUTTON", L"2. WYKONAJ (x5 prób)", WS_VISIBLE | WS_CHILD | BS_DEFPUSHBUTTON,
            425, 54, 175, 32, hWnd, (HMENU)IDC_BTN_RUN, nullptr, nullptr);

        hBtnBench = CreateWindowW(L"BUTTON", L"Benchmark CSV (1-64)", WS_VISIBLE | WS_CHILD | BS_PUSHBUTTON,
            610, 54, 165, 32, hWnd, (HMENU)IDC_BTN_BENCH, nullptr, nullptr);

        // Pasek postępu i linie statusu
        hProgress = CreateWindowExW(0, PROGRESS_CLASSW, nullptr, WS_VISIBLE | WS_CHILD | PBS_SMOOTH,
            15, 98, 950, 18, hWnd, (HMENU)IDC_PROGRESS, nullptr, nullptr);

        wchar_t infoInit[256];
        swprintf_s(infoInit, L"Wykryte procesory logiczne w systemie: %u (ustawiono domyslnie)  |  Obraz: [Nie wczytano pliku BMP]", logicalCores);
        hLblInfo = CreateWindowW(L"STATIC", infoInit, WS_VISIBLE | WS_CHILD,
            15, 124, 950, 20, hWnd, (HMENU)IDC_LBL_INFO, nullptr, nullptr);

        hLblTime = CreateWindowW(L"STATIC", L"Sredni czas wykonania (z 5 wywolan):   --- ms", WS_VISIBLE | WS_CHILD,
            15, 146, 950, 22, hWnd, (HMENU)IDC_LBL_TIME, nullptr, nullptr);

        hLblStatus = CreateWindowW(L"STATIC", L"Status: Gotowy. Wczytaj nieskompresowany plik 24-bit BMP.", WS_VISIBLE | WS_CHILD,
            15, 170, 950, 20, hWnd, (HMENU)IDC_LBL_STATUS, nullptr, nullptr);

        // Ustawienie czcionki dla wszystkich dzieci okna
        EnumChildWindows(hWnd, [](HWND hChild, LPARAM lParam) -> BOOL {
            SendMessageW(hChild, WM_SETFONT, (WPARAM)lParam, TRUE);
            return TRUE;
            }, (LPARAM)hAppFont);
        break;
    }

    case WM_COMMAND: {
        int wmId = LOWORD(wParam);
        int wmEvent = HIWORD(wParam);

        if (wmId == IDC_CMB_THREADS && wmEvent == CBN_SELCHANGE) {
            int idx = (int)SendMessageW(hCmbThreads, CB_GETCURSEL, 0, 0);
            if (idx != CB_ERR) {
                wchar_t val[16];
                SendMessageW(hCmbThreads, CB_GETLBTEXT, idx, (LPARAM)val);
                SetWindowTextW(hEditThreads, val);
            }
        }
        else if (wmId == IDC_BTN_LOAD) {
            wchar_t filePath[MAX_PATH] = L"";
            OPENFILENAMEW ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = hWnd;
            ofn.lpstrFilter = L"Pliki obrazow 24-bit BMP (*.bmp)\0*.bmp\0Wszystkie pliki (*.*)\0*.*\0";
            ofn.lpstrFile = filePath;
            ofn.nMaxFile = MAX_PATH;
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;

            if (GetOpenFileNameW(&ofn)) {
                std::wstring err;
                if (LoadBmpFile(filePath, err)) {
                    wchar_t infoBuf[512];
                    swprintf_s(infoBuf, L"Wczytano obraz BMP: %d x %d px  |  Stride: %d B  |  Rozmiar bufora BGR: %.2f MB",
                        g_img.width, g_img.height, g_img.stride, g_img.srcPixels.size() / (1024.0 * 1024.0));
                    SetWindowTextW(hLblInfo, infoBuf);
                    SetWindowTextW(hLblStatus, L"Status: Obraz wczytany poprawnie. Wybierz biblioteke DLL i kliknij WYKONAJ.");
                    InvalidateRect(hWnd, nullptr, TRUE);
                }
                else {
                    MessageBoxW(hWnd, err.c_str(), L"Blad walidacji pliku wejsciowego", MB_ICONERROR);
                }
            }
        }
        else if (wmId == IDC_BTN_SAVE) {
            if (!g_img.loaded) {
                MessageBoxW(hWnd, L"Brak przetworzonego obrazu do zapisania!", L"Uwaga", MB_ICONWARNING);
                break;
            }
            wchar_t filePath[MAX_PATH] = L"wynik.bmp";
            OPENFILENAMEW ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = hWnd;
            ofn.lpstrFilter = L"Obraz 24-bit BMP (*.bmp)\0*.bmp\0";
            ofn.lpstrFile = filePath;
            ofn.nMaxFile = MAX_PATH;
            ofn.lpstrDefExt = L"bmp";
            ofn.Flags = OFN_OVERWRITEPROMPT;

            if (GetSaveFileNameW(&ofn)) {
                if (SaveBmpFile(filePath)) {
                    SetWindowTextW(hLblStatus, L"Status: Zapisano obraz wynikowy na dysku.");
                }
            }
        }
        else if (wmId == IDC_BTN_RUN) {
            RunSelectedAlgorithm(hWnd);
        }
        else if (wmId == IDC_BTN_BENCH) {
            RunFullBenchmarkCSV(hWnd);
        }
        break;
    }

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hWnd, &ps);

        RECT rcClient;
        GetClientRect(hWnd, &rcClient);
        int topY = 200;
        int availW = (rcClient.right - rcClient.left) - 45;
        int availH = (rcClient.bottom - topY) - 45;
        int boxW = availW / 2;

        SetBkMode(hdc, TRANSPARENT);
        SelectObject(hdc, hAppFont);
        TextOutW(hdc, 15, topY, L"Obraz wejściowy (Oryginał BGR):", 31);
        TextOutW(hdc, 30 + boxW, topY, L"Obraz wyjściowy (Po pikselizacji):", 34);

        RECT rcLeft{ 15, topY + 24, 15 + boxW, topY + 24 + availH };
        RECT rcRight{ 30 + boxW, topY + 24, 30 + boxW * 2, topY + 24 + availH };
        FillRect(hdc, &rcLeft, (HBRUSH)GetStockObject(DKGRAY_BRUSH));
        FillRect(hdc, &rcRight, (HBRUSH)GetStockObject(DKGRAY_BRUSH));

        if (g_img.loaded && boxW > 10 && availH > 10) {
            SetStretchBltMode(hdc, HALFTONE);
            BITMAPINFO bmi{};
            bmi.bmiHeader = g_img.infoHeader;

            StretchDIBits(hdc, rcLeft.left + 2, rcLeft.top + 2, boxW - 4, availH - 4,
                0, 0, g_img.width, g_img.height,
                g_img.srcPixels.data(), &bmi, DIB_RGB_COLORS, SRCCOPY);

            StretchDIBits(hdc, rcRight.left + 2, rcRight.top + 2, boxW - 4, availH - 4,
                0, 0, g_img.width, g_img.height,
                g_img.dstPixels.data(), &bmi, DIB_RGB_COLORS, SRCCOPY);
        }

        EndPaint(hWnd, &ps);
        break;
    }

    case WM_DESTROY:
        if (hAppFont) DeleteObject(hAppFont);
        PostQuitMessage(0);
        break;

    default:
        return DefWindowProcW(hWnd, message, wParam, lParam);
    }
    return 0;
}

int APIENTRY wWinMain(HINSTANCE hInstance, HINSTANCE, LPWSTR, int nCmdShow) {
    WNDCLASSEXW wcex{};
    wcex.cbSize = sizeof(WNDCLASSEXW);
    wcex.style = CS_HREDRAW | CS_VREDRAW;
    wcex.lpfnWndProc = WndProc;
    wcex.hInstance = hInstance;
    wcex.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wcex.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wcex.lpszClassName = L"PixelizationWindowClass";
    RegisterClassExW(&wcex);

    HWND hWnd = CreateWindowW(L"PixelizationWindowClass",
        L"Języki Asemblerowe - Projekt: Pikselizacja Obrazu (C++ vs ASM x64 AVX2)",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, 0, 1000, 680,
        nullptr, nullptr, hInstance, nullptr);

    if (!hWnd) return FALSE;
    ShowWindow(hWnd, nCmdShow);
    UpdateWindow(hWnd);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return (int)msg.wParam;
}