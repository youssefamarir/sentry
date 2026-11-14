

#pragma once


#define I2C_ROOT_PORT     I2C_NUM_0
#define I2C_ROOT_SDA      1
#define I2C_ROOT_SCL      2
#define I2C_ROOT_HZ       100000

#define TCA_ADDR_MIN      0x70
#define TCA_ADDR_MAX      0x77
#define TCA_CH_MCP        0
#define TCA_CH_BME        1
#define TCA_CH_CAM        2

#define MCP_ADDR          0x20
#define BME_ADDR_PRIMARY  0x77
#define BME_ADDR_SECOND   0x76
#define BME_CHIP_ID       0x61






#define TP_DIN            47
#define TP_CLK            48
#define TP_DO             15
#define TP_Z_THRESHOLD    350


#define MCP_A_TP_RST      0
#define MCP_A_LCD_BL      1
#define MCP_A_LCD_RST     2
#define MCP_A_FAN         3
#define MCP_A_BUZZER      4
#define MCP_A_LED_POE     5
#define MCP_A_LED_USB     6
#define MCP_A_LED_BAT     7

#define MCP_B_CAM_PWDN    0
#define MCP_B_MQ2_HEAT    1
#define MCP_B_STATUS2     3
#define MCP_B_STATUS1     4
#define MCP_B_STATUS3     5
#define MCP_B_TP_INT      6


#define LCD_SCLK          4
#define LCD_MOSI          5
#define LCD_CS            6
#define LCD_DC            7
#define LCD_SPI_HZ        (40*1000*1000)


#define ETH_CLK           13
#define ETH_MISO          12
#define ETH_MOSI          11
#define ETH_CS            14
#define ETH_INT           10
#define ETH_RST           9



#define CAM_PIN_XCLK      18
#define CAM_PIN_PCLK      21
#define CAM_PIN_VSYNC     17
#define CAM_PIN_HREF      16
#define CAM_PIN_D2        44
#define CAM_PIN_D3        45
#define CAM_PIN_D4        42
#define CAM_PIN_D5        43
#define CAM_PIN_D6        40
#define CAM_PIN_D7        41
#define CAM_PIN_D8        38
#define CAM_PIN_D9        39


#define ADC_BAT_GPIO      3
#define ADC_MQ2_GPIO      8
#define BAT_DIV_RATIO     2.0f
#define MQ2_DIV_RATIO     2.5f


#define BUZZER_SELF_DRIVE 1
#define POWER_STATUS_ACTIVE_LOW 0
#define FAN_ON_F          86.0f
#define FAN_OFF_F         82.0f
#define MQ2_PRESENT_MV    80
#define MQ2_WARMUP_S      180
