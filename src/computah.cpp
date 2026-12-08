#include <Arduino.h>
#include <SoftwareSerial.h>
#include <SPI.h>
#include <SD.h>

// Mole buttons in solenoid order, followed by Start and Difficulty.
constexpr uint8_t button_pins[] = {A0, A1, A2, A3, A4, A5, 9};
constexpr uint8_t button_count = sizeof(button_pins) / sizeof(button_pins[0]);
constexpr uint8_t start_button = 5;
constexpr uint8_t difficulty_button = 6;
constexpr unsigned long debounce_ms = 20;

struct ButtonState {
  bool last_reading;
  bool pressed;
  bool pressed_edge;
  unsigned long last_change_ms;
};

ButtonState buttons[button_count] = {};

int max_moles_up = 1;
int time_to_hit = 5; // seconds

int difficulty = 1;
bool playing = false;

// SD Card Chip Select Pin
const int chipSelect = 10;
const char eventLogFile[] = "events.csv";
bool sd_available = false;

bool append_log_row(const char* row, size_t length) {
  // Sync within write() so it reports SD errors before close().
  File file = SD.open(eventLogFile, FILE_WRITE | O_SYNC);
  if (!file) return false;

  bool saved = file.write(reinterpret_cast<const uint8_t*>(row), length) == length;
  file.close();
  return saved;
}

// CSV columns: difficulty,event,mole,reaction_ms,game_time_ms
bool log_event(const char* event, int mole, long reaction_ms,
               unsigned long game_time_ms) {
  if (!sd_available) return false;

  char row[48];
  int length;
  if (reaction_ms >= 0) {
    length = snprintf(row, sizeof(row), "%d,%s,%d,%ld,%lu\r\n",
                      difficulty, event, mole, reaction_ms, game_time_ms);
  } else {
    length = snprintf(row, sizeof(row), "%d,%s,%d,,%lu\r\n",
                      difficulty, event, mole, game_time_ms);
  }
  return length > 0 && static_cast<size_t>(length) < sizeof(row) &&
         append_log_row(row, static_cast<size_t>(length));
}

// LCD Driver Class
class LCD_Driver {
  private:
    SoftwareSerial lcd_serial;

  public:
    LCD_Driver(int rx_pin, int tx_pin): lcd_serial(rx_pin, tx_pin) {}

    void begin() {
      lcd_serial.begin(9600);
      delay(500);
    }
    
    void clear_screen() {
      lcd_serial.write(0xFE); // Command prefix
      lcd_serial.write(0x01); // Clear screen command
      delay(10);              // Short delay for the LCD to process
    }

    void set_row(int row) {
      lcd_serial.write(0xFE); // Command prefix
      switch(row) {
        case 0: lcd_serial.write(0x80); break;
        case 1: lcd_serial.write(0xC0); break;
        case 2: lcd_serial.write(0x94); break;
        case 3: lcd_serial.write(0xD4); break;
      }
      delay(10);
    }

    void print(const char* input_string) {
        lcd_serial.print(input_string);
    }
};

void read_buttons() {
  const unsigned long now = millis();
  for (uint8_t i = 0; i < button_count; ++i) {
    ButtonState &button = buttons[i];
    const bool reading = digitalRead(button_pins[i]) == HIGH;
    button.pressed_edge = false;

    if (reading != button.last_reading) {
      button.last_reading = reading;
      button.last_change_ms = now;
    }

    if (reading != button.pressed && now - button.last_change_ms >= debounce_ms) {
      button.pressed = reading;
      button.pressed_edge = reading;
    }
  }
}

// Set difficulty parameters
void set_difficulty(int diff, int &max_moles, int &t_hit) {
  switch (diff) {
    case 1: // Easy
      max_moles = 1;
      t_hit = 10;
      break;
    case 2: // Medium
      max_moles = 1;
      t_hit = 5;
      break;
    case 3: // Hard
      max_moles = 1;
      t_hit = 3;
      break;
    default:
      max_moles = 1;
      t_hit = 10;
      break;
  }
}

LCD_Driver lcd(7, 8); // Arduino RX, TX

void setup() {
  // Solenoid pins output configuration
  pinMode(2, OUTPUT);
  pinMode(3, OUTPUT);
  pinMode(4, OUTPUT);
  pinMode(5, OUTPUT);
  pinMode(6, OUTPUT);

  // Buttons are active high with external pull-down resistors.
  for (uint8_t pin : button_pins) {
    pinMode(pin, INPUT);
  }

  lcd.begin();

  // Initialize the SD card and add the CSV header once.
  sd_available = SD.begin(chipSelect);
  if (sd_available && !SD.exists(eventLogFile)) {
    const char header[] = "difficulty,event,mole,reaction_ms,game_time_ms\r\n";
    sd_available = append_log_row(header, sizeof(header) - 1);
  }

  // Initial LCD display
  lcd.clear_screen();
  lcd.set_row(0);
  lcd.print("Difficulty: Easy");
  if (!sd_available) {
    lcd.set_row(1);
    lcd.print("No SD logging");
  }
}

void loop() {
  read_buttons();

  static unsigned long game_start_time = 0;
  static unsigned long last_mole_change_time = 0;
  static bool mole_active[5] = {false, false, false, false, false};
  static unsigned long mole_spawn_time[5] = {0};
  static bool initialized_game = false;
  static bool log_write_failed = false;
  static unsigned long total_reaction_time = 0;
  static unsigned int hit_count = 0;

  if (!playing) {
    // Handle difficulty switching and game start
    if (buttons[difficulty_button].pressed_edge) {
      if (difficulty == 3) {
        difficulty = 1;
      } else {
        difficulty++;
      }

      lcd.clear_screen();
      switch(difficulty) {
        case 1: lcd.print("Difficulty: Easy"); break;
        case 2: lcd.print("Difficulty: Medium"); break;
        case 3: lcd.print("Difficulty: Hard"); break;
      }
    } 
    else if (buttons[start_button].pressed_edge) {
      playing = true;
      initialized_game = false;
    }
  } 
  else {
    unsigned long current_time = millis();

    // Game Session Initialization
    if (!initialized_game) {
      set_difficulty(difficulty, max_moles_up, time_to_hit);
      game_start_time = current_time;
      last_mole_change_time = current_time;
      log_write_failed = false;
      total_reaction_time = 0;
      hit_count = 0;
      
      for (int i = 0; i < 5; i++) {
        mole_active[i] = false;
        digitalWrite(i + 2, LOW); // Solenoids on pins 2-6
      }
      
      lcd.clear_screen();
      lcd.print("Reaction Test...");
      initialized_game = true;
    }

    // Run game session for 30 seconds
    if (current_time - game_start_time >= 30000) {
      playing = false;
      for (int i = 0; i < 5; i++) {
        digitalWrite(i + 2, LOW);
      }
      lcd.clear_screen();
      if (hit_count > 0) {
        char buf[20];
        snprintf(buf, sizeof(buf), "Avg: %lums", total_reaction_time / hit_count);
        lcd.print(buf);
      } else {
        lcd.print("Avg: No hits");
      }
      lcd.set_row(1);
      if (!sd_available) {
        lcd.print("No SD logging");
      } else if (log_write_failed) {
        lcd.print("SD write failed");
      } else {
        lcd.print("Data Saved to SD");
      }
      delay(3000);

      // Reset to difficulty screen
      lcd.clear_screen();
      lcd.print("Difficulty: ");
      switch(difficulty) {
        case 1: lcd.print("Easy"); break;
        case 2: lcd.print("Medium"); break;
        case 3: lcd.print("Hard"); break;
      }
      return;
    }

    // Check button hits and log reaction times
    for (int i = 0; i < 5; i++) {
      if (mole_active[i] && buttons[i].pressed_edge) {
        unsigned long reaction_time = current_time - mole_spawn_time[i];
        total_reaction_time += reaction_time;
        ++hit_count;
        mole_active[i] = false;
        digitalWrite(i + 2, LOW); // Drop mole solenoid
        last_mole_change_time = current_time;

        if (!log_event("HIT", i, reaction_time, current_time - game_start_time)) {
          log_write_failed = true;
        }

        // Display reaction time feedback on LCD
        lcd.clear_screen();
        lcd.set_row(0);
        char buf[20];
        sprintf(buf, "React: %lums", reaction_time);
        lcd.print(buf);
      }
      
      // Handle mole timeout (if child doesn't hit in time)
      if (mole_active[i] && (current_time - mole_spawn_time[i] > (unsigned long)(time_to_hit * 1000))) {
        mole_active[i] = false;
        digitalWrite(i + 2, LOW);
        last_mole_change_time = current_time;
        if (!log_event("MISS", i, -1, current_time - game_start_time)) {
          log_write_failed = true;
        }
      }
    }

    // Count currently active moles
    int active_count = 0;
    for (int i = 0; i < 5; i++) {
      if (mole_active[i]) active_count++;
    }

    // Wait at least a second after a mole drops before raising another.
    if (active_count < max_moles_up && (current_time - last_mole_change_time > 1000)) {
      int candidate = random(0, 5);
      int attempts = 0;
      while (mole_active[candidate] && attempts < 5) {
        candidate = (candidate + 1) % 5;
        attempts++;
      }
      if (!mole_active[candidate]) {
        mole_active[candidate] = true;
        digitalWrite(candidate + 2, HIGH); // Raise solenoid (pins 2 to 6)
        mole_spawn_time[candidate] = millis();
        last_mole_change_time = mole_spawn_time[candidate];
      }
    }
  }
}
