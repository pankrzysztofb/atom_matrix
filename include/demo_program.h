#pragma once

// Ten sam program, co startowy w edytorze: zielona kropka, przycisk Atoma zamienia ją w czerwone serce.
static const char DEMO_JSON[] = R"json({
  "loops": [
    {
      "while": {"type": "bool", "value": true},
      "actions": [
        {
          "type": "if_else",
          "condition": {"type": "atom_pressed"},
          "then": [{"type": "matrix", "icon": "HEART", "color": "RED"}],
          "else": [{"type": "matrix", "icon": "DOT", "color": "GREEN"}]
        }
      ]
    }
  ]
})json";
