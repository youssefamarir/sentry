// SENTRY custom PCB (Senior Design Fall 2026, Group 2) - pin and address map.
// MCU: ESP32-S3-WROOM-1-N16R8. Source: SD2_Pin_Out.docx.
#pragma once

// ---------------- I2C root bus -> TCA9548A mux ----------------
#define I2C_ROOT_PORT     I2C_NUM_0
#define I2C_ROOT_SDA      1
#define I2C_ROOT_SCL      2
#define I2C_ROOT_HZ       100000

#define TCA_ADDR_MIN      0x70
#define TCA_ADDR_MAX      0x77
#define TCA_CH_MCP        0      // SD0/SC0 -> MCP23017
#define TCA_CH_BME        1      // SD1/SC1 -> BME688
#define TCA_CH_CAM        2      // SD2/SC2 -> OV5640 SCCB (0x3C) - opened only while the camera is configured

#define MCP_ADDR          0x20
#define BME_ADDR_PRIMARY  0x77   // Adafruit BME688 default (SDO floating/high)
#define BME_ADDR_SECOND   0x76   // SDO tied to GND
#define BME_CHIP_ID       0x61

// ---------------- XPT2046 resistive touch (4" ST7796S module) ----------------
// Bit-banged SPI on the LCD header pins that used to carry the round screen's I2C touch:
//   header SDA  (IO47) -> T_DIN      header SCL (IO48) -> T_CLK
//   header MISO (IO15) -> T_DO       header RST (MCP GPA0) -> T_CS (held low)
//   header INT  (MCP GPB6) -> T_IRQ  (not needed, pressure is read instead)
#define TP_DIN            47
#define TP_CLK            48
#define TP_DO             15
#define TP_Z_THRESHOLD    350

// ---------------- MCP23017 port A ----------------
#define MCP_A_TP_RST      0      // now T_CS of the XPT2046
#define MCP_A_LCD_BL      1
#define MCP_A_LCD_RST     2
#define MCP_A_FAN         3
#define MCP_A_BUZZER      4
#define MCP_A_LED_POE     5
#define MCP_A_LED_USB     6
#define MCP_A_LED_BAT     7
// ---------------- MCP23017 port B ----------------
#define MCP_B_CAM_PWDN    0
#define MCP_B_MQ2_HEAT    1
#define MCP_B_STATUS2     3
#define MCP_B_STATUS1     4
#define MCP_B_STATUS3     5
#define MCP_B_TP_INT      6

// ---------------- LCD (ST7796S 4.0" 480x320) on SPI3 ----------------
#define LCD_SCLK          4
#define LCD_MOSI          5
#define LCD_CS            6
#define LCD_DC            7
#define LCD_SPI_HZ        (40*1000*1000)   // drop to 26 MHz if long jumper wires give a noisy picture

// ---------------- W5500 Ethernet on SPI2 (unchanged from dev board) ----------------
#define ETH_CLK           13
#define ETH_MISO          12
#define ETH_MOSI          11
#define ETH_CS            14
#define ETH_INT           10
#define ETH_RST           9

// ---------------- OV5640 camera (Adafruit breakout), DVP 8-bit: D2..D9 = sensor Y2..Y9 ----------------
// From SD2_Pin_Out. PD = MCP23017 GPB0 (MCP_B_CAM_PWDN). RT is pulled up on the breakout.
#define CAM_PIN_XCLK      18
#define CAM_PIN_PCLK      21
#define CAM_PIN_VSYNC     17
#define CAM_PIN_HREF      16
#define CAM_PIN_D2        44     // RXD0 (UART0 RX - console is on USB, so it is free)
#define CAM_PIN_D3        45     // strapping pin: camera is kept powered down through reset
#define CAM_PIN_D4        42
#define CAM_PIN_D5        43     // TXD0
#define CAM_PIN_D6        40
#define CAM_PIN_D7        41
#define CAM_PIN_D8        38
#define CAM_PIN_D9        39

// ---------------- Analog ----------------
#define ADC_BAT_GPIO      3      // ADC1_CH2, 100k/100k divider -> Vbat/2
#define ADC_MQ2_GPIO      8      // ADC1_CH7, 15k/10k divider -> AO * 0.4
#define BAT_DIV_RATIO     2.0f
#define MQ2_DIV_RATIO     2.5f

// ---------------- Behaviour switches ----------------
#define BUZZER_SELF_DRIVE 1      // 1 = CMI-1295IC has its own oscillator (DC on = tone)
#define POWER_STATUS_ACTIVE_LOW 0
#define FAN_ON_F          86.0f
#define FAN_OFF_F         82.0f
#define MQ2_PRESENT_MV    80     // sensor-side mV below this = not connected
#define MQ2_WARMUP_S      180    // MQ-2 output drifts for a few minutes after the heater turns on
