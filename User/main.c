#include "stm32f10x.h"
#include "BSP.h"
#include "Usart.h"
#include "LED.h"
#include "OLED.h"
#include "System_State.h"
#include "rc522.h"
#include "beep.h"
#include "Key.h"
#include "dht11.h"
#include "GPS.h"
// #include "mn316.h"  // 鏆傛椂灞忚斀 MN316 妯″潡
#include "Delay.h"
#include <string.h>
#include <stdio.h>

#define WAIT_BLINK_PERIOD_MS 300
#define SHORT_BEEP_MS 50
#define LONG_BEEP_MS 180
#define DUPLICATE_HINT_MS 1000
#define LONG_PRESS_MS 800
#define SENSOR_REFRESH_MS 1000
#define TRANSPORT_TASK_PERIOD_MS 100
#define RFID_TASK_PERIOD_MS 50
#define MQTT_UPLOAD_PERIOD_MS 10000
#define KEY2_EVENT_NONE 0
#define KEY2_EVENT_SHORT 1
#define KEY2_EVENT_LONG 2
#define KEY2_SHORT_MIN_MS 10

static uint32_t system_tick = 0;
static uint8_t last_card_id[5] = {0};
static uint8_t card_present = 0;
static uint32_t last_blink_tick = 0;
static uint32_t last_sensor_tick = 0;
static uint32_t last_upload_tick = 0;
static uint8_t dht_ready = 0;
static uint8_t last_stored_count = 0;
static uint16_t key2_hold_ms = 0;
static uint8_t key2_long_triggered = 0;
static uint8_t key2_prev_level = 1;
static uint8_t key13_up = 1;

static void Transport_ReadTempHumidity(float *temp, float *humi)
{
    uint8_t humi_h = 0;
    uint8_t humi_l = 0;
    uint8_t temp_h = 0;
    uint8_t temp_l = 0;

    if (temp == NULL || humi == NULL)
    {
        return;
    }

    if (DHT11_Read_Data(&humi_h, &humi_l, &temp_h, &temp_l) == 0)
    {
        *temp = (float)temp_h + ((float)temp_l / 10.0f);
        *humi = (float)humi_h + ((float)humi_l / 10.0f);
    }
    else
    {
        *temp = g_system_state.transport.temperature;
        *humi = g_system_state.transport.humidity;
    }
}

static void RFID_Beep(uint16_t on_ms)
{
    BEEP_On();
    Delay_ms(on_ms);
    BEEP_Off();
}

static void RFID_BeepTwice(void)
{
    RFID_Beep(SHORT_BEEP_MS);
    Delay_ms(60);
    RFID_Beep(SHORT_BEEP_MS);
}

static void RFID_LED_BlinkTwice(void (*led_on)(void))
{
    uint8_t i;
    for (i = 0; i < 2; i++)
    {
        LED_All_Off();
        led_on();
        Delay_ms(100);
        LED_All_Off();
        Delay_ms(100);
    }
}

static void RFID_ShowWaitingState(void)
{
    System_State_SetStorageUIState(STORAGE_UI_WAITING);
    System_State_ClearPendingCard();
    LED_All_Off();
    key2_hold_ms = 0;
    key2_long_triggered = 0;
    key2_prev_level = 1;
    key13_up = 1;
    KEY_Scan(1);
}

static void RFID_FinishEnrollment(void)
{
    RFID_Beep(LONG_BEEP_MS);
    System_State_SetEnrollmentActive(0);
    System_State_SetTransportView(0);
    System_State_UpdateTripID();
    System_State_GenerateTripID();
    System_State_SetPage(PAGE_TRANSPORT);
    LED_All_Off();
    LED_Green_On();
    key2_hold_ms = 0;
    key2_long_triggered = 0;
    key2_prev_level = 1;
    KEY_Scan(1);
    Usart1_Printf("[RFID] Enrollment finished, Trip=%s\r\n",
        System_State_GetTripID());
}

static uint8_t RFID_GetKey2Event(uint16_t elapsed_ms)
{
    if (KEY2 == 0U)
    {
        if (key2_prev_level != 0U)
        {
            key2_prev_level = 0U;
            key2_hold_ms = 0;
            key2_long_triggered = 0;
            return KEY2_EVENT_NONE;
        }

        if (key2_hold_ms < LONG_PRESS_MS)
        {
            key2_hold_ms = (uint16_t)(key2_hold_ms + elapsed_ms);
            if (key2_hold_ms > LONG_PRESS_MS)
            {
                key2_hold_ms = LONG_PRESS_MS;
            }
        }

        if (key2_hold_ms >= LONG_PRESS_MS && key2_long_triggered == 0U)
        {
            key2_long_triggered = 1U;
            Usart1_Printf("[KEY2] Long press detected\r\n");
            return KEY2_EVENT_LONG;
        }
    }
    else
    {
        if (key2_prev_level == 0U)
        {
            key2_prev_level = 1U;
            if (key2_long_triggered == 0U && key2_hold_ms >= KEY2_SHORT_MIN_MS)
            {
                key2_hold_ms = 0;
                return KEY2_EVENT_SHORT;
            }
        }

        key2_prev_level = 1U;
        key2_hold_ms = 0;
        key2_long_triggered = 0;
    }

    return KEY2_EVENT_NONE;
}

static uint8_t RFID_CheckFinishEnrollmentRequest_Waiting(void)
{
    uint16_t hold_ms = 0;

    if (KEY2 != 0U)
    {
        return 0;
    }

    Delay_ms(10);
    if (KEY2 != 0U)
    {
        return 0;
    }
    hold_ms = 10;

    while (KEY2 == 0U)
    {
        Delay_ms(10);
        hold_ms += 10;

        if (hold_ms >= LONG_PRESS_MS)
        {
            while (KEY2 == 0U)
            {
                Delay_ms(10);
            }
            key2_hold_ms = 0;
            key2_long_triggered = 0;
            key2_prev_level = 1;
            Usart1_Printf("[KEY2] Long press detected\r\n");
            return 1;
        }
    }

    return 0;
}

static uint8_t RFID_ScanKey13(void)
{
    if (key13_up && (KEY1 == 0U || KEY3 == 0U))
    {
        Delay_ms(10);
        if (KEY1 == 0U)
        {
            key13_up = 0U;
            return KEY1_PRES;
        }
        if (KEY3 == 0U)
        {
            key13_up = 0U;
            return KEY3_PRES;
        }
    }
    else if (KEY1 == 1U && KEY3 == 1U)
    {
        key13_up = 1U;
    }

    return 0;
}

static void RFID_HandleCardDetected(uint8_t *card_id)
{
    LED_All_Off();
    LED_Yellow_On();
    RFID_Beep(SHORT_BEEP_MS);

    if (System_State_CheckCardExists(card_id))
    {
        RFID_LED_BlinkTwice(LED_Red_On);
        RFID_BeepTwice();
        System_State_SetStorageUIState(STORAGE_UI_DUPLICATE);
        g_system_state.storage.last_card_status = CARD_STATUS_DUPLICATE;
        Usart1_Printf("[RFID] Duplicate card!\r\n");
        Delay_ms(DUPLICATE_HINT_MS);
        RFID_ShowWaitingState();
        return;
    }

    System_State_SetPendingCard(card_id);
    System_State_SetStorageUIState(STORAGE_UI_CARD_DETECTED);
    System_State_SetWarehouse(g_system_state.storage.current_warehouse);

    while (1)
    {
        uint8_t key;
        uint8_t key2_event;

        OLED_Display_Update();
        key = RFID_ScanKey13();
        key2_event = RFID_GetKey2Event(10);

        if (key2_event == KEY2_EVENT_LONG)
        {
            memset(last_card_id, 0, sizeof(last_card_id));
            card_present = 0;
            System_State_SetCardID(NULL);
            RFID_FinishEnrollment();
            break;
        }

        if (key == KEY1_PRES)
        {
            uint8_t warehouse = g_system_state.storage.pending_warehouse;
            if (warehouse > 1)
            {
                System_State_SetWarehouse(warehouse - 1);
            }
            RFID_Beep(SHORT_BEEP_MS);
        }
        else if (key == KEY3_PRES)
        {
            uint8_t warehouse = g_system_state.storage.pending_warehouse;
            if (warehouse < 4)
            {
                System_State_SetWarehouse(warehouse + 1);
            }
            RFID_Beep(SHORT_BEEP_MS);
        }
        else if (key2_event == KEY2_EVENT_SHORT)
        {
            RFID_LED_BlinkTwice(LED_Green_On);
            RFID_Beep(LONG_BEEP_MS);

            if (System_State_AddCard(card_id, g_system_state.storage.pending_warehouse))
            {
                Usart1_Printf("[RFID] Added! Warehouse: %d Total: %d\r\n",
                    g_system_state.storage.pending_warehouse,
                    g_system_state.storage.stored_count);
            }

            Delay_ms(100);
            RFID_ShowWaitingState();
            break;
        }

        Delay_ms(10);
    }
}

static void RFID_Task_Process(void)
{
    uint8_t card_id[5];
    uint8_t status;
    
    if (!g_system_state.storage.enrollment_active)
    {
        return;
    }
    
    if (g_system_state.storage.ui_state == STORAGE_UI_WAITING)
    {
        if ((system_tick - last_blink_tick) >= WAIT_BLINK_PERIOD_MS)
        {
            LED_Yellow_Toggle();
            last_blink_tick = system_tick;
        }
        
        if (RFID_CheckFinishEnrollmentRequest_Waiting())
        {
            memset(last_card_id, 0, sizeof(last_card_id));
            card_present = 0;
            System_State_SetCardID(NULL);
            RFID_FinishEnrollment();
            return;
        }
    }
    
    status = MFRC522_Check(card_id);
    
    if (status == MI_OK)
    {
        uint8_t same = 1;
        uint8_t i;
        for (i = 0; i < 5; i++)
        {
            if (card_id[i] != last_card_id[i])
            {
                same = 0;
                break;
            }
        }
        
        if (!same)
        {
            memcpy(last_card_id, card_id, 5);
            System_State_SetCardID(card_id);
            card_present = 1;
            
            Usart1_Printf("[RFID] New card: %02X%02X%02X%02X%02X\r\n",
                card_id[0], card_id[1], card_id[2], card_id[3], card_id[4]);
            
            RFID_HandleCardDetected(card_id);
        }
    }
    else
    {
        if (card_present)
        {
            memset(last_card_id, 0, 5);
            card_present = 0;
            System_State_SetCardID(NULL);
            Usart1_Printf("[RFID] Card removed\r\n");
            RFID_ShowWaitingState();
        }
    }
}

static void Transport_Task_Process(void)
{
    float temp;
    float humi;
    GPS_Data_t *gps;

    GPS_Process();
    gps = GPS_GetData();
    System_State_SetGPS(g_system_state.transport.temperature,
        g_system_state.transport.humidity,
        gps->valid,
        gps->longitude,
        gps->latitude,
        gps->time);

    if (!g_system_state.storage.enrollment_active)
    {
        if (!dht_ready)
        {
            dht_ready = (uint8_t)(DHT11_Init() == 0);
            Usart1_Printf("[DHT11] Retry %s\r\n", dht_ready ? "OK" : "FAIL");
        }

        if (g_system_state.current_page != PAGE_TRANSPORT)
        {
            System_State_SetPage(PAGE_TRANSPORT);
        }

        if ((system_tick - last_sensor_tick) >= SENSOR_REFRESH_MS)
        {
            Transport_ReadTempHumidity(&temp, &humi);
            if (dht_ready)
            {
                System_State_SetTransportTH(temp, humi);
                System_State_UpdateTripID();

                Usart1_Printf("[ENV] Trip=%s T=%d.%dC H=%d.%d%%\r\n",
                    System_State_GetTripID(),
                    (int)temp,
                    ((int)(temp * 10.0f)) % 10,
                    (int)humi,
                    ((int)(humi * 10.0f)) % 10);
            }
            else
            {
                System_State_SetTransportTH(0.0f, 0.0f);
                Usart1_Printf("[ENV] DHT11 read skipped\r\n");
            }
            last_sensor_tick = system_tick;
        }
    }
}

static void Transport_KeyPage_Process(void)
{
    uint8_t key;

    if (g_system_state.storage.enrollment_active)
    {
        return;
    }

    if (g_system_state.current_page != PAGE_TRANSPORT)
    {
        return;
    }

    key = KEY_Scan(0);
    if (key == KEY1_PRES)
    {
        System_State_SetTransportView(0);
        Usart1_Printf("[UI] Transport page -> TH\r\n");
    }
    else if (key == KEY3_PRES)
    {
        System_State_SetTransportView(1);
        Usart1_Printf("[UI] Transport page -> GPS\r\n");
    }
}

static void MQTT_Task_Process(void)
{
    // MN316 妯″潡鏆傛椂灞忚斀锛屼笉鎵ц MQTT 鍔熻兘
    /*
    char card_uuid[16];

    if (!MN316_IsConnected())
    {
        Usart1_Printf("[MQTT] Reconnecting...\r\n");
        MN316_Init();
        return;
    }

    if (g_system_state.storage.stored_count != last_stored_count)
    {
        uint8_t idx = g_system_state.storage.stored_count - 1;
        if (idx < MAX_STORAGE_COUNT)
        {
            sprintf(card_uuid, "%02X%02X%02X%02X%02X",
                g_system_state.storage.stored_cards[idx][0],
                g_system_state.storage.stored_cards[idx][1],
                g_system_state.storage.stored_cards[idx][2],
                g_system_state.storage.stored_cards[idx][3],
                g_system_state.storage.stored_cards[idx][4]);

            uint8_t wh = g_system_state.storage.current_warehouse;

            Usart1_Printf("[MQTT] Uploading card: %s, WH: %d\r\n", card_uuid, wh);
            MN316_PublishCard(System_State_GetTripID(), card_uuid, wh);
        }
        last_stored_count = g_system_state.storage.stored_count;
    }

    if (!g_system_state.storage.enrollment_active && g_system_state.trip_active)
    {
        if ((system_tick - last_upload_tick) >= MQTT_UPLOAD_PERIOD_MS)
        {
            char lon[16], lat[16], time[12];
            strncpy(lon, (char *)g_system_state.transport.gps_longitude, 15);
            strncpy(lat, (char *)g_system_state.transport.gps_latitude, 15);
            strncpy(time, (char *)g_system_state.transport.gps_time, 11);
            lon[15] = '\0';
            lat[15] = '\0';
            time[11] = '\0';

            Usart1_Printf("[MQTT] Uploading transport data\r\n");
            MN316_PublishTransport(
                System_State_GetTripID(),
                g_system_state.transport.temperature,
                g_system_state.transport.humidity,
                lon,
                lat,
                time
            );
            last_upload_tick = system_tick;
        }
    }
    */
}

void SysTick_Handler(void)
{
    system_tick++;
}

int main(void)
{
    BSP_Init();
    Usart1_Printf("\r\n========================================\r\n");
    Usart1_Printf("System Starting...\r\n");
    Usart1_Printf("========================================\r\n");
    LED_Green_On();
    System_State_Init();
    MFRC522_Init();
    Delay_ms(100);
    RFID_ShowWaitingState();
    KEY_Scan(1);
    Usart1_Printf("[RFID] Task started\r\n");
    Usart1_Printf("[RFID] Waiting for card...\r\n");
    GPS_Init();
    dht_ready = (uint8_t)(DHT11_Init() == 0);
    Usart1_Printf("[DHT11] Init %s\r\n", dht_ready ? "OK" : "FAIL");
    if (dht_ready)
    {
        float temp, humi;
        Transport_ReadTempHumidity(&temp, &humi);
        System_State_SetTransportTH(temp, humi);
    }
    last_sensor_tick = system_tick;
    last_upload_tick = system_tick;
    Usart1_Printf("[MQTT] MN316 module disabled, skipping...\r\n");
    OLED_Display_Init();
    Usart1_Printf("[OLED] Task started\r\n");

    while (1)
    {
        RFID_Task_Process();

        Transport_KeyPage_Process();

        OLED_Display_Update();

        Transport_Task_Process();

        MQTT_Task_Process();

        Delay_ms(5);
        system_tick += 5;
    }
}




