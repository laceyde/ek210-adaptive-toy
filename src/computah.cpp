#include <Arduino.h>
#include <SoftwareSerial.h>
#include <SPI.h>
#include <SD.h>

// Globals (Fixed memory leaks by using static arrays instead of dynamic allocation)
bool button_array[9] = {0};
bool rising_edge[9] = {0};
unsigned long last_debounce_time[9] = {0};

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

// Reads from a 3 by 3 button matrix
void read_buttons(bool btn_arr[], bool rise_edge[]) {
  // 0-4 reserved for moles
  // 7 reserved for start game
  // 8 reserved for change difficulty
  const int out[] = {A3, A2, A1};
  const int in[] = {9, 8, 7};
  
  unsigned long current_time = millis();

  for(int i = 0; i < 3; i++) {
    digitalWrite(out[0], LOW);
    digitalWrite(out[1], LOW);
    digitalWrite(out[2], LOW);

    digitalWrite(out[i], HIGH);
    
    for(int j = 0; j < 3; j++) {
      int index = 3 * i + j;
      bool raw_reading = digitalRead(in[j]);

      rise_edge[index] = false;

      if (raw_reading == btn_arr[index]) {
        last_debounce_time[index] = current_time;
      }
      else if ((current_time - last_debounce_time[index]) > 20) {
        // Detect rising edge (LOW to HIGH transition)
        if (raw_reading == HIGH) {
          rise_edge[index] = true;
        }

        // Commit the new debounced state
        btn_arr[index] = raw_reading;
        
        // Reset timer for next state change
        last_debounce_time[index] = current_time;
      }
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

LCD_Driver lcd = LCD_Driver(A4, A5);

void setup() {
  // Solenoid pins output configuration
  pinMode(2, OUTPUT);
  pinMode(3, OUTPUT);
  pinMode(4, OUTPUT);
  pinMode(5, OUTPUT);
  pinMode(6, OUTPUT);

  // Matrix output pins
  pinMode(A1, OUTPUT);
  pinMode(A2, OUTPUT);
  pinMode(A3, OUTPUT);

  // Matrix input pins
  pinMode(7, INPUT);
  pinMode(8, INPUT);
  pinMode(9, INPUT);

  lcd.begin();

  // Initialize the SD card and add the CSV header once.
  sd_available = SD.begin(chipSelect);
  if (sd_available && !SD.exists(eventLogFile)) {
    const char header[] = "difficulty,event,mole,reaction_ms,game_time_ms\r\n";
    sd_available = append_log_row(header, sizeof(header) - 1);
  }

  if (!sd_available) {
    lcd.set_row(0);
    lcd.print("SD Card Failed!");
    while(1);
  }
  
  // Initial LCD display
  lcd.set_row(0);
  lcd.print("Difficulty: Easy");
}

void loop() {
  read_buttons(button_array, rising_edge);

  static unsigned long game_start_time = 0;
  static unsigned long last_spawn_time = 0;
  static bool mole_active[5] = {false, false, false, false, false};
  static unsigned long mole_spawn_time[5] = {0};
  static bool initialized_game = false;
  static bool log_write_failed = false;

  if (!playing) {
    // Handle difficulty switching and game start
    if (rising_edge[8]) {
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
    else if (rising_edge[7]) {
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
      last_spawn_time = current_time;
      log_write_failed = false;
      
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
      lcd.print("Session Complete");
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
      if (mole_active[i] && rising_edge[i]) {
        unsigned long reaction_time = current_time - mole_spawn_time[i];
        mole_active[i] = false;
        digitalWrite(i + 2, LOW); // Drop mole solenoid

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

    // Spawn new moles
    if (active_count < max_moles_up && (current_time - last_spawn_time > 1000)) {
      int candidate = random(0, 5);
      int attempts = 0;
      while (mole_active[candidate] && attempts < 5) {
        candidate = (candidate + 1) % 5;
        attempts++;
      }
      if (!mole_active[candidate]) {
        mole_active[candidate] = true;
        digitalWrite(candidate + 2, HIGH); // Raise solenoid (pins 2 to 6)
        mole_spawn_time[candidate] = current_time;
        last_spawn_time = current_time;
      }
    }
  }
}
