// =============================================================================
// Temat projektu:      Pikselizacja obrazu (Image Pixelization)
// Opis algorytmu:      Biblioteka DLL wysokiego poziomu (C++) realizujaca
//                      pikselizacje obrazu 24-bit BMP w wyznaczonym pasmie
//                      wierszy. Wykorzystuje wylacznie arytmetyke calkowita.
// Data wykonania:      Semestr zimowy, Rok akademicki 2026/2027
// Autor:               Martin Huc
// Wersja programu:     1.2
// Historia zmian:
//   v1.0 - Pierwsza wersja funkcji referencyjnej C++
//   v1.1 - Ujednolicenie sygnatury ABI x64 z biblioteka asemblerowa
//   v1.2 - Dodanie komentarzy dokumentacyjnych zgodnych z wymogami projektu
// =============================================================================

#include "pch.h"
#include <cstdint>
#include <algorithm>

// =============================================================================
// Nazwa procedury:     PixelizeBlockRangeCPP
// Opis procedury:      Wykonuje algorytm pikselizacji dla zadanego zakresu
//                      wierszy obrazu [startY, endY) na buforze BGR.
// Parametry wejsciowe:
//   srcPtr - wskaznik na bufor wejsciowy surowych danych BGR (const uint8_t*)
//   dstPtr - wskaznik na bufor wyjsciowy surowych danych BGR (uint8_t*)
//   width  - szerokosc obrazu w pikselach (int, > 0)
//   stride - szerokosc wiersza w bajtach wyrownana do 4 bajtow (int)
//   startY - wiersz poczatkowy dla biezacego watku (int, >= 0)
//   endY   - wiersz koncowy dla biezacego watku (int, <= height)
//   blockN - rozmiar boku kwadratowego bloku pikselizacji N (int, 1..256)
// Parametry wyjsciowe:
//   Brak (void) - zmodyfikowane piksele zapisywane sa w buforze dstPtr.
// =============================================================================
extern "C" __declspec(dllexport) void __stdcall PixelizeBlockRangeCPP(
    const uint8_t* srcPtr,
    uint8_t* dstPtr,
    int width,
    int stride,
    int startY,
    int endY,
    int blockN)
{
    for (int by = startY; by < endY; by += blockN)
    {
        const int yEnd = (std::min)(by + blockN, endY);

        for (int bx = 0; bx < width; bx += blockN)
        {
            const int xEnd = (std::min)(bx + blockN, width);

            uint32_t sumB = 0;
            uint32_t sumG = 0;
            uint32_t sumR = 0;

            // Akumulacja skladowych B, G, R wewnatrz bloku NxN (tylko typy calkowite)
            for (int y = by; y < yEnd; ++y)
            {
                const uint8_t* rowPtr = srcPtr + static_cast<size_t>(y) * stride + static_cast<size_t>(bx) * 3;
                for (int x = bx; x < xEnd; ++x)
                {
                    sumB += rowPtr[0];
                    sumG += rowPtr[1];
                    sumR += rowPtr[2];
                    rowPtr += 3;
                }
            }

            const uint32_t count = static_cast<uint32_t>(yEnd - by) * static_cast<uint32_t>(xEnd - bx);
            const uint8_t avgB = static_cast<uint8_t>(sumB / count);
            const uint8_t avgG = static_cast<uint8_t>(sumG / count);
            const uint8_t avgR = static_cast<uint8_t>(sumR / count);

            // Propagacja wyliczonego koloru sredniego na caly blok w buforze wyjsciowym
            for (int y = by; y < yEnd; ++y)
            {
                uint8_t* outPtr = dstPtr + static_cast<size_t>(y) * stride + static_cast<size_t>(bx) * 3;
                for (int x = bx; x < xEnd; ++x)
                {
                    outPtr[0] = avgB;
                    outPtr[1] = avgG;
                    outPtr[2] = avgR;
                    outPtr += 3;
                }
            }
        }
    }
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD  ul_reason_for_call, LPVOID lpReserved)
{
    return TRUE;
}