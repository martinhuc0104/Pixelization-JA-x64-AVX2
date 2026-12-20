; =============================================================================
; Temat projektu:      Pikselizacja obrazu (Image Pixelization)
; Opis algorytmu:      Obliczenie sredniej arytmetycznej skladowych BGR wewnatrz
;                      kwadratowych blokow NxN pikseli oraz propagacja koloru.
;                      Implementacja wykorzystuje instrukcje wektorowe AVX2 (YMM)
;                      do rownoleglej konwersji uint8->uint16 (VPMOVZXBW) oraz
;                      akumulacji pionowej 16 skladowych jednoczesnie (VPADDW).
; Data wykonania:      Semestr zimowy, Rok akademicki 2026/2027
; Autor:               Martin Huc
; Wersja programu:     1.2
; Historia zmian:
;   v1.0 - Bazowa implementacja skalarna x64 zgodna z konwencja ABI Windows
;   v1.1 - Dodanie wektoryzacji AVX2 (rejestry 256-bit YMM, rozkazy VPMOVZXBW/VPADDW)
;   v1.2 - Pelne zabezpieczenie rejestrow nieulotnych i obsluga warunkow brzegowych
; =============================================================================

.code

; =============================================================================
; Nazwa procedury:     PixelizeBlockRangeASM
; Opis procedury:      Przetwarza zadany zakres wierszy obrazu 24-bit BMP (BGR)
;                      w pojedynczym watku roboczym (dekompozycja pasmowa).
; Parametry wejsciowe (Microsoft x64 Calling Convention):
;   RCX - srcPtr     : Wskaznik na bufor wejsciowy obrazu BGR (uint8_t*)
;   RDX - dstPtr     : Wskaznik na bufor wyjsciowy obrazu BGR (uint8_t*)
;   R8D - width      : Szerokosc obrazu w pikselach (int, > 0)
;   R9D - stride     : Dlugosc wiersza w bajtach wyrownana do 4B (int, >= width*3)
;   [RSP+40] - startY: Indeks poczatkowego wiersza pasma dla watku (int, >= 0)
;   [RSP+48] - endY  : Indeks koncowego wiersza pasma (int, <= height)
;   [RSP+56] - blockN: Rozmiar boku bloku pikselizacji N (int, 1..256)
; Parametry wyjsciowe:
;   Brak (void) - wynik zapisywany bezposrednio w buforze wskazywanym przez RDX.
; Rejestry i znaczniki ulegajace zmianie:
;   Ulotne: RAX, RCX, RDX, R8, R9, R10, R11, XMM0-XMM5 / YMM0-YMM5, flagi RFLAGS.
;   Nieulotne (RBX, RBP, RDI, RSI, R12-R15) sa zachowywane na stosie (PUSH/POP).
; =============================================================================
PixelizeBlockRangeASM PROC
    ; --- Prolog: zachowanie wszystkich rejestrow nieulotnych wg x64 ABI ---
    push rbp
    push rbx
    push rdi
    push rsi
    push r12
    push r13
    push r14
    push r15
    sub rsp, 88                     ; Lokalne zmienne na stosie watku (brak zmiennych globalnych)

    ; --- Zapisanie parametrow wejsciowych w lokalnej ramce stosu ---
    mov [rsp+0], rcx                ; [rsp+0]  = srcPtr (adres bazowy wejscia)
    mov [rsp+8], rdx                ; [rsp+8]  = dstPtr (adres bazowy wyjscia)
    movsxd rax, r8d
    mov [rsp+16], rax               ; [rsp+16] = width (64-bit)
    movsxd rax, r9d
    mov [rsp+24], rax               ; [rsp+24] = stride (64-bit, wyrownany do 4B)

    ; Odczyt parametrow ze stosu (8 rejestrow * 8B = 64B + 88B = 152B przesuniecia + 40B Shadow Space = 192)
    movsxd r12, dword ptr [rsp+192] ; R12 = by (aktualny wiersz poczatku bloku = startY)
    movsxd r13, dword ptr [rsp+200] ; R13 = endY (koniec pasma przypisanego do watku)
    movsxd r14, dword ptr [rsp+208] ; R14 = blockN (rozmiar bloku N)

    cmp r12, r13                    ; Sprawdzenie czy watek otrzymal niepusty zakres wierszy
    jge DoneProc                    ; Jesli startY >= endY, zakoncz natychmiast

LoopBY:
    cmp r12, r13                    ; Czy przetworzono wszystkie rzedy blokow w pasmie?
    jge DoneProc

    ; Wyznaczenie rzeczywistego konca bloku w pionie: yEnd = min(by + blockN, endY)
    mov rax, r12
    add rax, r14                    ; RAX = by + blockN
    cmp rax, r13
    cmovg rax, r13                  ; Warunek brzegowy dolnej krawedzi pasma
    mov [rsp+32], rax               ; [rsp+32] = yEnd

    xor r15, r15                    ; R15 = bx = 0 (poczatek bloku w poziomie)

LoopBX:
    cmp r15, [rsp+16]               ; Czy bx >= width?
    jge NextBY

    ; Wyznaczenie rzeczywistego konca bloku w poziomie: xEnd = min(bx + blockN, width)
    mov rax, r15
    add rax, r14                    ; RAX = bx + blockN
    cmp rax, [rsp+16]
    cmovg rax, [rsp+16]             ; Warunek brzegowy prawej krawedzi obrazu
    mov [rsp+40], rax               ; [rsp+40] = xEnd

    ; Zerowanie akumulatorow 32-bitowych dla skladowych B, G, R
    xor ebx, ebx                    ; EBX = sumB (suma skladowej Blue)
    xor ebp, ebp                    ; EBP = sumG (suma skladowej Green)
    xor edi, edi                    ; EDI = sumR (suma skladowej Red)

    mov rsi, r12                    ; RSI = y = by (biezacy wiersz wewnatrz bloku)

SumRowLoop:
    cmp rsi, [rsp+32]               ; Czy y >= yEnd?
    jge AvgCalc

    ; Obliczenie adresu poczatku biezacego wycinka wiersza: srcPtr + y*stride + bx*3
    mov rax, rsi
    imul rax, [rsp+24]              ; RAX = y * stride
    add rax, [rsp+0]                ; RAX = srcPtr + y * stride
    lea r8, [r15 + r15*2]           ; R8 = bx * 3 (zaawansowane adresowanie indeksowe)
    add r8, rax                     ; R8 = wskaznik na pierwszy piksel (bx, y) w wierszu

    mov r9, [rsp+40]
    sub r9, r15                     ; R9 = liczba pikseli w tym wierszu bloku (xCount = xEnd - bx)

    ; --- WEKTORYZACJA AVX2: Przetwarzanie po 5 pikseli (15 bajtow BGR) w 256-bit YMM ---
    vpxor ymm3, ymm3, ymm3          ; YMM3 = wektorowy akumulator 16-bitowych slow (16 x uint16)
    xor r10, r10                    ; R10 = licznik wektorowych paczek w wierszu (max 250 pikseli bez nadmiaru uint16)

Vec5Loop:
    cmp r9, 6                       ; Wymagamy min. 6 pikseli w buforze, aby bezpiecznie wczytac 16 bajtow (XMM)
    jl VecFlush
    cmp r10, 50                     ; 50 paczek * 5 pikseli = 250 pikseli (ochrona przed przepelnieniem uint16 <= 65535)
    jge VecFlush

    vmovdqu xmm0, xmmword ptr [r8]  ; Wczytanie 16 bajtow (5 pelnych pikseli BGR + 1 bajt) z pamieci
    vpmovzxbw ymm1, xmm0            ; AVX2: Rozszerzenie bezznakowe 16 bajtow (uint8) do 16 slow 16-bit (uint16) w YMM1
    vpaddw ymm3, ymm3, ymm1         ; AVX2: Rownolegle dodanie 16 skladowych 16-bitowych w jednym cyklu

    add r8, 15                      ; Przesuniecie wskaznika o 5 pikseli (5 * 3 bajty = 15 bajtow)
    sub r9, 5                       ; Zmniejszenie liczby pozostalych pikseli o 5
    inc r10
    jmp Vec5Loop

VecFlush:
    test r10, r10                   ; Czy wykonano chociaz jedna iteracje wektorowa AVX2?
    jz ScalarPixelLoop

    ; Zrzut 256-bitowego akumulatora YMM3 na stos watku i redukcja kanalow B, G, R
    vmovdqu ymmword ptr [rsp+48], ymm3
    ; W YMM3 mamy zsumowane 15 slow odpowiadajacych 5 pikselom:
    ; Slowa [0, 3, 6, 9, 12]  -> Kanal Blue
    ; Slowa [1, 4, 7, 10, 13] -> Kanal Green
    ; Slowa [2, 5, 8, 11, 14] -> Kanal Red
    movzx eax, word ptr [rsp+48]
    add ebx, eax
    movzx eax, word ptr [rsp+54]
    add ebx, eax
    movzx eax, word ptr [rsp+60]
    add ebx, eax
    movzx eax, word ptr [rsp+66]
    add ebx, eax
    movzx eax, word ptr [rsp+72]
    add ebx, eax                    ; Dodanie 5 sum czesciowych Blue do EBX

    movzx eax, word ptr [rsp+50]
    add ebp, eax
    movzx eax, word ptr [rsp+56]
    add ebp, eax
    movzx eax, word ptr [rsp+62]
    add ebp, eax
    movzx eax, word ptr [rsp+68]
    add ebp, eax
    movzx eax, word ptr [rsp+74]
    add ebp, eax                    ; Dodanie 5 sum czesciowych Green do EBP

    movzx eax, word ptr [rsp+52]
    add edi, eax
    movzx eax, word ptr [rsp+58]
    add edi, eax
    movzx eax, word ptr [rsp+64]
    add edi, eax
    movzx eax, word ptr [rsp+70]
    add edi, eax
    movzx eax, word ptr [rsp+76]
    add edi, eax                    ; Dodanie 5 sum czesciowych Red do EDI

    vpxor ymm3, ymm3, ymm3          ; Wyzerowanie YMM3 na wypadek kolejnej porcji w bardzo szerokim bloku
    xor r10, r10
    cmp r9, 6
    jge Vec5Loop

ScalarPixelLoop:
    test r9, r9                     ; Czy zostaly pojedyncze piksele na koncu bloku (ogon 1..5 pikseli)?
    jz NextSumRow

    movzx eax, byte ptr [r8]        ; Odczyt skladowej Blue (uint8 -> uint32)
    add ebx, eax
    movzx eax, byte ptr [r8+1]      ; Odczyt skladowej Green (uint8 -> uint32)
    add ebp, eax
    movzx eax, byte ptr [r8+2]      ; Odczyt skladowej Red (uint8 -> uint32)
    add edi, eax

    add r8, 3                       ; Kolejny piksel (+3 bajty)
    dec r9
    jmp ScalarPixelLoop

NextSumRow:
    inc rsi                         ; Kolejny wiersz wewnatrz bloku (y++)
    jmp SumRowLoop

AvgCalc:
    ; Obliczenie lacznej liczby pikseli w bloku: count = (yEnd - by) * (xEnd - bx)
    mov r8, [rsp+32]
    sub r8, r12                     ; R8 = wysokosc biezacego bloku (yEnd - by)
    mov r9, [rsp+40]
    sub r9, r15                     ; R9 = szerokosc biezacego bloku (xEnd - bx)
    imul r8, r9                     ; R8 = count (pole powierzchni bloku w pikselach)

    ; Dzielenie calkowite bez znaku (eliminacja typu float!) dla kanalow B, G, R
    mov eax, ebx
    xor edx, edx
    div r8d                         ; EAX = avgB = sumB / count
    mov r10b, al                    ; R10B = srednia skladowa Blue (uint8)

    mov eax, ebp
    xor edx, edx
    div r8d                         ; EAX = avgG = sumG / count
    mov r11b, al                    ; R11B = srednia skladowa Green (uint8)

    mov eax, edi
    xor edx, edx
    div r8d                         ; EAX = avgR = sumR / count
    mov bl, al                      ; BL = srednia skladowa Red (uint8)

    ; --- PROPAGACJA KOLORU: Zapis sredniej do wszystkich pikseli bloku w buforze wyjsciowym ---
    mov rsi, r12                    ; RSI = y = by

FillRowLoop:
    cmp rsi, [rsp+32]               ; Czy y >= yEnd?
    jge NextBX

    mov rax, rsi
    imul rax, [rsp+24]              ; RAX = y * stride
    add rax, [rsp+8]                ; RAX = dstPtr + y * stride
    lea rcx, [r15 + r15*2]          ; RCX = bx * 3 (adresowanie bazowo-indeksowe ze skala)
    add rcx, rax                    ; RCX = wskaznik docelowy na piksel (bx, y)

    mov r9, [rsp+40]
    sub r9, r15                     ; R9 = liczba pikseli do zamalowania w wierszu bloku

FillPixLoop:
    mov byte ptr [rcx], r10b        ; Zapis avgB
    mov byte ptr [rcx+1], r11b      ; Zapis avgG
    mov byte ptr [rcx+2], bl        ; Zapis avgR
    add rcx, 3
    dec r9
    jnz FillPixLoop

    inc rsi                         ; y++
    jmp FillRowLoop

NextBX:
    add r15, r14                    ; bx += blockN (kolejny blok w prawo)
    jmp LoopBX

NextBY:
    add r12, r14                    ; by += blockN (kolejny rzad blokow w dol)
    jmp LoopBY

DoneProc:
    vzeroupper                      ; Czyszczenie gornych 128 bitow rejestrow YMM (wymog AVX2 ABI)
    add rsp, 88
    pop r15
    pop r14
    pop r13
    pop r12
    pop rsi
    pop rdi
    pop rbx
    pop rbp
    ret
PixelizeBlockRangeASM ENDP

END