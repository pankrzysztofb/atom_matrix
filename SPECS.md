# Atom Studio — specyfikacja edytora

Edytor klockowy w przeglądarce dla sześciolatka. Programuje M5Atom Matrix v1.1 na bazie Atomic Motion v1.2, sterowany padem 8BitDo Lite 2. Program leci na Atoma jako JSON, bez kompilacji C++.

Kolorystyka jest osobnym krokiem. Ta specyfikacja jej nie zamyka.

## Język na klockach

Komendy po angielsku: `IF`, `ELSE`, `WHILE`, `AND`, `OR`, `NOT`, `TRUE`, `FALSE`.

Reszta po polsku: przycisk, gałka, serwo, silnik, matryca.

## Sprzęt, który edytor obsługuje teraz

- Serwa SV1–SV4, kąt.
- Silniki M1–M2, moc od -127 do 127.
- Pad: A B X Y, R1 L1 R2 L2, ▲ ▼ ◀ ▶.
- Gałki, napisy ze strzałką kierunku:
  - L ↔ lewa, lewo–prawo
  - L ↕ lewa, góra–dół
  - R ↔ prawa, lewo–prawo
  - R ↕ prawa, góra–dół
- Matryca LED 5×5.
- Przycisk pod matrycą.
- Żyroskop i akcelerometr (BMI270 albo MPU6886 w Atomie): przechylenie (stopnie) i obrót (°/s) na osiach X Y Z.

Wartości gałek z pada to zakres około -512…511. Dziecko przelicza je klockiem MAPUJ.
Przechylenie to około −90…90°. Obrót to prędkość w °/s (stojący ≈ 0).

## Szuflady

### Pętle

- **WHILE** — klocek w kształcie C. W środku są klocki, które kręcą się, dopóki warunek jest prawdziwy.
- W warunku od razu siedzi **TRUE / FALSE** ustawione na **TRUE**. Pętla chodzi bez końca, dopóki dziecko nie podmieni warunku.
- Na płótnie może leżeć kilka WHILE obok siebie. Każdy jest osobnym zachowaniem (na przykład napęd i matryca).

### Logika

- **IF**
- **IF / ELSE**
- porównanie: `<` `>` `=`
- **AND / OR**
- **NOT**
- **TRUE / FALSE** — reporter, wartości TRUE albo FALSE

### Wejścia

Pad i przycisk Atoma w jednej szufladzie.

- **przycisk wciśnięty?** — A B X Y, R1 L1 R2 L2, ▲ ▼ ◀ ▶
- **gałka** — L ↔, L ↕, R ↔, R ↕
- **przycisk Atoma wciśnięty?** — przycisk pod matrycą
- **pad podłączony** — TRUE, gdy pad jest połączony. WHILE z tym klockiem chodzi tylko wtedy. Inne pętle chodzą także bez pada.
- **przechylenie** — X Y Z, kąt w stopniach (do balansu: MAP na moc silnika)
- **obrót** — X Y Z, prędkość obrotu w °/s (hamowanie bujania)
- **tick** — sekundy od poprzedniego przebiegu pętli (ok. 0,01…0,02). Do `prędkość += a × tick`.

### Wyjścia

Serwa, silniki i matryca w jednej szufladzie.

- **Ustaw serwo** SV1–SV4, kąt
- **Ustaw silnik** M1–M2, moc
- **Ustaw matrycę** — jeden klocek. Dropdown gotowych kształtów zostaje. Sposób na własny rysunek jest jeszcze otwarty.

### Liczby

- liczba
- **MAPUJ** — jedyne przeliczanie zakresu (gałka na kąt serwa składa się z MAPUJ, nie z osobnego klocka)
- **+ − × ÷**

### Zmienne

- **ustaw [nazwa] na [wartość]** — nazwa to pole tekstowe z podpowiedziami. Dziecko wybiera istniejącą albo wpisuje nową. Bez listy rozwijanej i bez osobnego przycisku „utwórz zmienną”.
- **zmień [nazwa] o [wartość]**
- **odczyt [nazwa]** — ta sama zasada nazw

## Pasek u góry

To nie są klocki.

- Napięcie baterii z bazy (układ INA226).
- Czy pad 8BitDo jest połączony. Napis ma pokazywać prawdziwy stan, nie stałą plakietkę.

## Edytor

- Jasny motyw. Ciemnego trybu nie ma.
- Klocki w stylu Zelos: warunki to sześciokąty, liczby to kapsułki, pola są białymi pastylkami z ciemnym tekstem.
- Kosza nie ma. Usuwanie: Delete / Backspace albo przeciągnięcie na lewy panel.
- Klik w szufladzie nie wstawia klocka. Obowiązuje przeciąganie.
- Blockly i czcionka są lokalne. Edytor działa bez internetu, gdy tablet jest w sieci Atoma.
- „Wgraj do robota” składa JSON i wysyła go na Atoma. Bez sieci pokazuje, że wysyłka jest tylko symulacją.

## JSON

Każdy WHILE na płótnie to jedna pętla. Warunek i akcje w środku są w jednym obiekcie.

```json
{
  "loops": [
    {
      "while": { "type": "bool", "value": true },
      "actions": [
        { "type": "servo", "channel": 1, "angle": 90 },
        {
          "type": "if_else",
          "condition": { "type": "btn_pressed", "btn": "R1" },
          "then": [{ "type": "motor", "channel": 1, "speed": 100 }],
          "else": [{ "type": "motor", "channel": 1, "speed": 0 }]
        }
      ]
    }
  ]
}
```

Gałka w MAPUJ zapisuje się jako oś `L↔`, `L↕`, `R↔` albo `R↕`. Kształt matrycy to nazwa z dropdownu. Własny rysunek, gdy powstanie, to 25 pikseli.

## Poza pierwszą wersją

Świadomie nie ma tych klocków: pętla z nazwą i ptaszkiem, „na starcie”, „czekaj”, „powtórz N razy”, „zatrzymaj silniki”, osobne „mapuj gałkę na serwo”, losowa liczba, pojedynczy piksel X Y, gotowe animacje.

### Sprzęt, który już jest, a edytor go nie używa

- **Podczerwień.** Dioda w Atomie nadaje. Da się nią mówić protokołem LEGO Power Functions (stare odbiorniki IR, kanały 1–4, moc silnika). To nie jest Powered Up — ten idzie po Bluetooth. Dioda jest mała, zasięg będzie krótki. Klocek: kanał, port, moc.
- **Prąd baterii.** Napięcie jest w pasku. INA226 mierzy też prąd i moc; można je dodać do paska, nie jako klocek.
- **Porty Grove na bazie** (dwa gniazda HY2.0). Dodatkowe czujniki, na przykład odległość. Najpierw musiałby powstać konkretny czujnik w zestawie.

### Pomysły na później

- **Własny rysunek matrycy** na tym samym klocku co kształty. Dropdown zostaje. Brakuje tylko sposobu narysowania 25 pikseli, który da się pokazać dziecku.
- **Podgląd pada na żywo** w edytorze: które przyciski są wciśnięte i gdzie stoją gałki. Obok plakietki „połączony”, nie zamiast klocków.
- **Kilka programów w pamięci Atoma.** Dziecko wybiera nazwę i wgrywa, Atom trzyma więcej niż jeden plik.
- **Ucz i powtarzaj.** Dziecko rusza serwami padem, nagrywa ruch i przypina go do przycisku. To osobny tryb, nie klocek w pierwszej szufladzie.
- **Czekaj.** Wróci, jeśli sekwencje na matrycy albo ruchy serw będą potrzebować pauzy. Dziś pętla WHILE tego nie ma i tak ma zostać.
