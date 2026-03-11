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
#include "mn316.h"
#include "cJSON.h"
#include "Delay.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define LOOP_PERIOD_MS          5U
#define KEY_DEBOUNCE_MS         20U
#define KEY_SHORT_MIN_MS        30U
#define KEY2_LONG_PRESS_MS      300U

#define WAIT_BLINK_PERIOD_MS    300U
#define INBOUND_BLINK_PERIOD_MS 300U
#define SENSOR_REFRESH_MS       1000U
#define UI_REFRESH_MS           400U
#define MQTT_UPLOAD_PERIOD_MS   10000U

#define SHORT_BEEP_MS           80U
#define LONG_BEEP_MS            300U
#define FINISH_BEEP_MS          5000U

typedef enum
{
    APP_STATE_WAIT_CARD = 0,
    APP_STATE_SET_WAREHOUSE,
    APP_STATE_TRANSPORT,
    APP_STATE_INBOUND
} App_State_t;

typedef enum
{
    TRANSPORT_VIEW_TH = 0,
    TRANSPORT_VIEW_GPS
} Transport_View_t;

typedef struct
{
    uint8_t stable_level;
    uint8_t debounce_level;
    uint16_t debounce_ms;
    uint16_t press_ms;
    uint8_t short_event;
    uint8_t long_event;
    uint8_t long_reported;
} Key_State_t;

static App_State_t g_app_state = APP_STATE_WAIT_CARD;
static Transport_View_t g_transport_view = TRANSPORT_VIEW_TH;

static uint32_t g_tick_ms = 0U;
static uint32_t g_last_blink_ms = 0U;
static uint32_t g_last_sensor_ms = 0U;
static uint32_t g_last_ui_ms = 0U;
static uint32_t g_last_mqtt_upload_ms = 0U;

static uint8_t g_dht_ready = 0U;
static uint8_t g_transport_need_clear = 1U;
static uint8_t g_manifest_uploaded = 0U;

static uint8_t g_rfid_last_id[CARD_ID_LEN] = {0};
static uint8_t g_rfid_card_present = 0U;
static uint8_t g_pending_card_id[CARD_ID_LEN] = {0};

static uint8_t g_inbound_checked[MAX_STORAGE_COUNT] = {0};
static uint8_t g_inbound_remaining = 0U;
static uint8_t g_inbound_finished = 0U;
static uint8_t g_key2_block_until_release = 0U;

static Key_State_t g_key1;
static Key_State_t g_key2;
static Key_State_t g_key3;

static const char *App_StateName(App_State_t state)
{
    switch (state)
    {
        case APP_STATE_WAIT_CARD:
            return "WAIT_CARD";
        case APP_STATE_SET_WAREHOUSE:
            return "SET_WAREHOUSE";
        case APP_STATE_TRANSPORT:
            return "TRANSPORT";
        case APP_STATE_INBOUND:
            return "INBOUND";
        default:
            return "UNKNOWN";
    }
}

static void Transport_ReadTempHumidity(float *temp, float *humi)
{
    uint8_t humi_h;
    uint8_t humi_l;
    uint8_t temp_h;
    uint8_t temp_l;

    humi_h = 0U;
    humi_l = 0U;
    temp_h = 0U;
    temp_l = 0U;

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

static void App_DelayMs(uint16_t ms)
{
    Delay_ms(ms);
    g_tick_ms += ms;
}

static void LED_All_On(void)
{
    LED_Red_On();
    LED_Yellow_On();
    LED_Green_On();
}

static void Beep_Short(void)
{
    BEEP_On();
    App_DelayMs(SHORT_BEEP_MS);
    BEEP_Off();
}

static void Beep_Long(void)
{
    BEEP_On();
    App_DelayMs(LONG_BEEP_MS);
    BEEP_Off();
}

static uint8_t Card_Equals(uint8_t *a, uint8_t *b)
{
    uint8_t i;

    for (i = 0; i < CARD_ID_LEN; i++)
    {
        if (a[i] != b[i])
        {
            return 0U;
        }
    }

    return 1U;
}

static uint8_t RFID_PollNewCard(uint8_t *out_id)
{
    uint8_t id[CARD_ID_LEN];
    uint8_t status;

    status = MFRC522_Check(id);
    if (status == MI_OK)
    {
        if (!g_rfid_card_present || !Card_Equals(id, g_rfid_last_id))
        {
            memcpy(g_rfid_last_id, id, CARD_ID_LEN);
            g_rfid_card_present = 1U;
            memcpy(out_id, id, CARD_ID_LEN);
            return 1U;
        }
    }
    else if (g_rfid_card_present)
    {
        memset(g_rfid_last_id, 0, sizeof(g_rfid_last_id));
        g_rfid_card_present = 0U;
    }

    return 0U;
}

static uint8_t Storage_GetWarehouseByIndex(uint8_t index)
{
    uint8_t byte_index;
    uint8_t bit_shift;
    uint8_t encoded;

    if (index >= g_system_state.storage.stored_count)
    {
        return 1U;
    }

    byte_index = index / 4U;
    bit_shift = (uint8_t)((index % 4U) * 2U);
    encoded = (uint8_t)((g_system_state.storage.stored_warehouse_bits[byte_index] >> bit_shift) & 0x03U);

    return (uint8_t)(encoded + 1U);
}

static int Storage_FindCardIndex(uint8_t *id, uint8_t only_unchecked)
{
    uint8_t i;
    uint8_t j;
    uint8_t count;

    count = g_system_state.storage.stored_count;
    for (i = 0; i < count; i++)
    {
        uint8_t match;

        if (only_unchecked && g_inbound_checked[i])
        {
            continue;
        }

        match = 1U;
        for (j = 0; j < CARD_ID_LEN; j++)
        {
            if (g_system_state.storage.stored_cards[i][j] != id[j])
            {
                match = 0U;
                break;
            }
        }

        if (match)
        {
            return (int)i;
        }
    }

    return -1;
}

static void Key_Reset(Key_State_t *key)
{
    key->stable_level = 1U;
    key->debounce_level = 1U;
    key->debounce_ms = 0U;
    key->press_ms = 0U;
    key->short_event = 0U;
    key->long_event = 0U;
    key->long_reported = 0U;
}

static void Key_Sync(Key_State_t *key, uint8_t raw_level)
{
    key->stable_level = raw_level;
    key->debounce_level = raw_level;
    key->debounce_ms = 0U;
    key->press_ms = 0U;
    key->short_event = 0U;
    key->long_event = 0U;
    key->long_reported = (raw_level == 0U) ? 1U : 0U;
}

static void Keys_ResetAll(void)
{
    Key_Sync(&g_key1, (uint8_t)KEY1);
    Key_Sync(&g_key2, (uint8_t)KEY2);
    Key_Sync(&g_key3, (uint8_t)KEY3);
}

static void Key_Update(Key_State_t *key, uint8_t raw_level, uint16_t dt_ms, uint8_t enable_long)
{
    if ((key == &g_key2) && g_key2_block_until_release)
    {
        if (raw_level != 0U)
        {
            g_key2_block_until_release = 0U;
            Key_Sync(key, raw_level);
        }
        return;
    }

    if (raw_level != key->stable_level)
    {
        if (raw_level != key->debounce_level)
        {
            key->debounce_level = raw_level;
            key->debounce_ms = 0U;
        }
        else
        {
            if (key->debounce_ms < KEY_DEBOUNCE_MS)
            {
                key->debounce_ms = (uint16_t)(key->debounce_ms + dt_ms);
            }

            if (key->debounce_ms >= KEY_DEBOUNCE_MS)
            {
                uint8_t prev;

                prev = key->stable_level;
                key->stable_level = raw_level;
                key->debounce_ms = 0U;

                if (prev == 1U && raw_level == 0U)
                {
                    key->press_ms = 0U;
                    key->long_reported = 0U;
                    if (key == &g_key2)
                    {
                        Usart1_Printf("[KEY2] pressed, state=%s\r\n", App_StateName(g_app_state));
                    }
                }
                else if (prev == 0U && raw_level == 1U)
                {
                    if (!key->long_reported && key->press_ms >= KEY_SHORT_MIN_MS)
                    {
                        key->short_event = 1U;
                        if (key == &g_key2)
                        {
                            Usart1_Printf("[KEY2] short-ready, hold=%dms, state=%s\r\n",
                                key->press_ms,
                                App_StateName(g_app_state));
                        }
                    }
                    if (key == &g_key2)
                    {
                        Usart1_Printf("[KEY2] released, hold=%dms, long=%d, state=%s\r\n",
                            key->press_ms,
                            key->long_reported,
                            App_StateName(g_app_state));
                    }
                    key->press_ms = 0U;
                    key->long_reported = 0U;
                }
            }
        }
    }
    else
    {
        key->debounce_level = raw_level;
        key->debounce_ms = 0U;
    }

    if (key->stable_level == 0U)
    {
        if (key->press_ms < 60000U)
        {
            key->press_ms = (uint16_t)(key->press_ms + dt_ms);
        }

        if (enable_long && !key->long_reported && key->press_ms >= KEY2_LONG_PRESS_MS)
        {
            key->long_event = 1U;
            key->long_reported = 1U;
            if (key == &g_key2)
            {
                Usart1_Printf("[KEY2] long-ready, hold=%dms, state=%s\r\n",
                    key->press_ms,
                    App_StateName(g_app_state));
            }
        }
    }
}

static void Keys_UpdateAll(uint16_t dt_ms)
{
    Key_Update(&g_key1, (uint8_t)KEY1, dt_ms, 0U);
    Key_Update(&g_key2, (uint8_t)KEY2, dt_ms, 1U);
    Key_Update(&g_key3, (uint8_t)KEY3, dt_ms, 0U);
}

static uint8_t Key1_TakeShort(void)
{
    if (g_key1.short_event)
    {
        g_key1.short_event = 0U;
        return 1U;
    }
    return 0U;
}

static uint8_t Key2_TakeShort(void)
{
    if (g_key2.short_event)
    {
        g_key2.short_event = 0U;
        Usart1_Printf("[KEY2] short-consumed, state=%s\r\n", App_StateName(g_app_state));
        return 1U;
    }
    return 0U;
}

static uint8_t Key2_TakeLong(void)
{
    if (g_key2.long_event)
    {
        g_key2.long_event = 0U;
        Usart1_Printf("[KEY2] long-consumed, state=%s\r\n", App_StateName(g_app_state));
        return 1U;
    }
    return 0U;
}

static uint8_t Key3_TakeShort(void)
{
    if (g_key3.short_event)
    {
        g_key3.short_event = 0U;
        return 1U;
    }
    return 0U;
}

static void Key2_BlockUntilRelease(void)
{
    g_key2_block_until_release = 1U;
    g_key2.short_event = 0U;
    g_key2.long_event = 0U;
    g_key2.press_ms = 0U;
    g_key2.long_reported = 1U;
}

static void BuildCardUuidString(const volatile uint8_t *card_id, char *buf, uint16_t buf_size)
{
    if (buf == NULL || buf_size == 0U)
    {
        return;
    }

    if (card_id == NULL || buf_size < 11U)
    {
        buf[0] = '\0';
        return;
    }

    sprintf(buf, "%02X%02X%02X%02X%02X",
        card_id[0], card_id[1], card_id[2], card_id[3], card_id[4]);
}

static void BuildUploadTime(char *date_buf, uint16_t date_size, char *time_buf, uint16_t time_size)
{
    GPS_Data_t *gps;

    gps = GPS_GetData();
    GPS_FormatBeijingDateTime(gps, date_buf, date_size, time_buf, time_size);
}

static void MQTT_EnsureConnected(void)
{
    if (!MN316_IsConnected())
    {
        Usart1_Printf("[MQTT] Init MN316...\r\n");
        MN316_Init();
    }
}

static void MQTT_PublishManifest(void)
{
    cJSON *root;
    cJSON *cards;
    char *payload;
    char card_uuid[16];
    char upload_date[16];
    char upload_time[16];
    uint8_t i;

    MQTT_EnsureConnected();
    if (!MN316_IsConnected())
    {
        Usart1_Printf("[MQTT] Manifest publish skipped, module offline\r\n");
        return;
    }

    BuildUploadTime(upload_date, sizeof(upload_date), upload_time, sizeof(upload_time));

    root = cJSON_CreateObject();
    if (root == NULL)
    {
        Usart1_Printf("[MQTT] Manifest JSON create failed\r\n");
        return;
    }
    cards = cJSON_CreateArray();
    if (cards == NULL)
    {
        cJSON_Delete(root);
        Usart1_Printf("[MQTT] Manifest cards array create failed\r\n");
        return;
    }

    cJSON_AddStringToObject(root, "trip_id", System_State_GetTripID());
    cJSON_AddStringToObject(root, "upload_date", upload_date);
    cJSON_AddStringToObject(root, "upload_time", upload_time);
    cJSON_AddNumberToObject(root, "card_count", g_system_state.storage.stored_count);
    cJSON_AddItemToObject(root, "cards", cards);

    for (i = 0; i < g_system_state.storage.stored_count; i++)
    {
        cJSON *card;

        card = cJSON_CreateObject();
        if (card == NULL)
        {
            break;
        }

        BuildCardUuidString(g_system_state.storage.stored_cards[i], card_uuid, sizeof(card_uuid));
        cJSON_AddStringToObject(card, "uuid", card_uuid);
        cJSON_AddNumberToObject(card, "warehouse", Storage_GetWarehouseByIndex(i));
        cJSON_AddItemToArray(cards, card);
    }

    payload = cJSON_PrintBuffered(root, 256, 0);
    cJSON_Delete(root);
    if (payload == NULL)
    {
        Usart1_Printf("[MQTT] Manifest JSON print failed\r\n");
        return;
    }

    if (MN316_PublishManifest(payload))
    {
        g_manifest_uploaded = 1U;
    }
    free(payload);
}

static void MQTT_PublishTransportSnapshot(void)
{
    char date_buf[16];
    char time_buf[16];
    char address_buf[40];
    GPS_Data_t *gps;

    MQTT_EnsureConnected();
    if (!MN316_IsConnected())
    {
        Usart1_Printf("[MQTT] Transport publish skipped, module offline\r\n");
        return;
    }

    gps = GPS_GetData();
    BuildUploadTime(date_buf, sizeof(date_buf), time_buf, sizeof(time_buf));
    sprintf(address_buf, "%s,%s",
        gps->latitude[0] != '\0' ? gps->latitude : "NA",
        gps->longitude[0] != '\0' ? gps->longitude : "NA");

    if (MN316_PublishTransport(
        System_State_GetTripID(),
        g_system_state.transport.temperature,
        g_system_state.transport.humidity,
        gps->longitude[0] != '\0' ? gps->longitude : "NA",
        gps->latitude[0] != '\0' ? gps->latitude : "NA",
        date_buf,
        time_buf,
        address_buf
    ))
    {
        Usart1_Printf("[MQTT] Transport uploaded, date=%s time=%s\r\n", date_buf, time_buf);
    }
    else
    {
        Usart1_Printf("[MQTT] Transport upload failed\r\n");
    }
}

static void UI_ShowLineText(uint8_t line, const char *text)
{
    char buf[17];
    uint8_t i;

    for (i = 0; i < 16U && text[i] != '\0'; i++)
    {
        buf[i] = text[i];
    }
    buf[i] = '\0';

    OLED_ClearLine(line);
    OLED_ShowString(line, 1, buf);
}

static void UI_ShowWaitScreen(uint8_t clear_screen)
{
    char line[17];

    if (clear_screen)
    {
        OLED_Clear();
    }

    UI_ShowLineText(1, "Wait RFID Card");
    sprintf(line, "Cards:%3d", g_system_state.storage.stored_count);
    UI_ShowLineText(2, line);
    UI_ShowLineText(3, "Yellow Blink");
    UI_ShowLineText(4, "K2 Long->Trans");
}

static void UI_ShowDuplicateInfo(uint8_t *card_id)
{
    UI_ShowLineText(3, "Duplicate Card!");
    OLED_ClearLine(4);
    OLED_ShowString(4, 1, "ID:");
    OLED_ShowHexBytes(4, 4, card_id, CARD_ID_LEN);
}

static void UI_ShowSetWarehouse(void)
{
    char line[17];

    OLED_Clear();
    UI_ShowLineText(1, "Set Warehouse");

    OLED_ClearLine(2);
    OLED_ShowString(2, 1, "ID:");
    OLED_ShowHexBytes(2, 4, g_pending_card_id, CARD_ID_LEN);

    sprintf(line, "WH:%d", g_system_state.storage.pending_warehouse);
    UI_ShowLineText(3, line);
    UI_ShowLineText(4, "K1- K3+ K2OK");
}

static void UI_ShowTransportTH(void)
{
    char line[17];

    if (g_transport_need_clear)
    {
        OLED_Clear();
        g_transport_need_clear = 0U;
    }

    sprintf(line, "Trip:%.10s", System_State_GetTripID());
    UI_ShowLineText(1, line);

    sprintf(line, "T:%2d.%1dC H:%2d.%1d%%",
        (int)g_system_state.transport.temperature,
        ((int)(g_system_state.transport.temperature * 10.0f)) % 10,
        (int)g_system_state.transport.humidity,
        ((int)(g_system_state.transport.humidity * 10.0f)) % 10);
    UI_ShowLineText(2, line);

    sprintf(line, "Cards:%3d", g_system_state.storage.stored_count);
    UI_ShowLineText(3, line);
    UI_ShowLineText(4, "K1:TH K3:GPS");
}

static void UI_ShowTransportGPS(void)
{
    char line[17];
    char bj_date[16];
    char bj_time[16];
    char lat[12];
    char lon[12];
    GPS_Data_t *gps;

    gps = GPS_GetData();

    if (g_transport_need_clear)
    {
        OLED_Clear();
        g_transport_need_clear = 0U;
    }

    GPS_FormatBeijingDateTime(gps, bj_date, sizeof(bj_date), bj_time, sizeof(bj_time));

    sprintf(line, "DATE:%s", strlen(bj_date) > 5U ? bj_date + 5 : bj_date);
    UI_ShowLineText(1, line);

    sprintf(line, "TIME:%s", bj_time);
    UI_ShowLineText(2, line);

    strncpy(lat, gps->latitude, 11);
    lat[11] = '\0';
    sprintf(line, "LA:%s", lat[0] != '\0' ? lat : "--");
    UI_ShowLineText(3, line);

    strncpy(lon, gps->longitude, 11);
    lon[11] = '\0';
    sprintf(line, "LO:%s", lon[0] != '\0' ? lon : "--");
    UI_ShowLineText(4, line);
}

static void UI_ShowInboundStatus(uint8_t clear_screen)
{
    char line[17];

    if (clear_screen)
    {
        OLED_Clear();
    }

    UI_ShowLineText(1, "Inbound Mode");
    sprintf(line, "Trip:%.10s", System_State_GetTripID());
    UI_ShowLineText(2, line);
    sprintf(line, "Remain:%3d", g_inbound_remaining);
    UI_ShowLineText(3, line);
    UI_ShowLineText(4, "Scan RFID Card");
}

static void UI_ShowInboundMatch(uint8_t *card_id, uint8_t warehouse)
{
    char line[17];

    OLED_Clear();
    UI_ShowLineText(1, "Inbound OK");

    OLED_ClearLine(2);
    OLED_ShowString(2, 1, "ID:");
    OLED_ShowHexBytes(2, 4, card_id, CARD_ID_LEN);

    sprintf(line, "WH:%d N:%3d", warehouse, g_inbound_remaining);
    UI_ShowLineText(3, line);
    UI_ShowLineText(4, "Continue Scan");
}

static void UI_ShowInboundMismatch(uint8_t *card_id)
{
    OLED_Clear();
    UI_ShowLineText(1, "Inbound Error");

    OLED_ClearLine(2);
    OLED_ShowString(2, 1, "ID:");
    OLED_ShowHexBytes(2, 4, card_id, CARD_ID_LEN);

    UI_ShowLineText(3, "Card Not Match");
    UI_ShowLineText(4, "Try Again");
}

static void UI_ShowInboundFinished(void)
{
    OLED_Clear();
    UI_ShowLineText(1, "****************");
    UI_ShowLineText(2, "      END       ");
    UI_ShowLineText(3, "Inbound Done");
    UI_ShowLineText(4, "All LEDs ON");
}

static void App_EnterState(App_State_t state)
{
    g_app_state = state;
    g_last_ui_ms = g_tick_ms;
    Keys_ResetAll();

    if (state == APP_STATE_WAIT_CARD)
    {
        System_State_SetEnrollmentActive(1U);
        System_State_SetStorageUIState(STORAGE_UI_WAITING);
        System_State_ClearPendingCard();
        LED_All_Off();
        g_last_blink_ms = g_tick_ms;
        g_manifest_uploaded = 0U;
        UI_ShowWaitScreen(1U);
    }
    else if (state == APP_STATE_SET_WAREHOUSE)
    {
        System_State_SetEnrollmentActive(1U);
        LED_All_Off();
        LED_Yellow_On();
        UI_ShowSetWarehouse();
    }
    else if (state == APP_STATE_TRANSPORT)
    {
        System_State_SetEnrollmentActive(0U);
        System_State_SetPage(PAGE_TRANSPORT);
        LED_All_Off();
        LED_Green_On();
        g_transport_view = TRANSPORT_VIEW_TH;
        g_transport_need_clear = 1U;
        g_last_mqtt_upload_ms = g_tick_ms;
        UI_ShowTransportTH();
        if (!g_manifest_uploaded)
        {
            MQTT_PublishManifest();
        }
    }
    else
    {
        System_State_SetEnrollmentActive(0U);
        LED_All_Off();
        g_last_blink_ms = g_tick_ms;
        memset(g_inbound_checked, 0, sizeof(g_inbound_checked));
        g_inbound_remaining = g_system_state.storage.stored_count;
        g_inbound_finished = 0U;
        UI_ShowInboundStatus(1U);

        if (g_inbound_remaining == 0U)
        {
            g_inbound_finished = 1U;
            UI_ShowInboundFinished();
            BEEP_On();
            App_DelayMs(FINISH_BEEP_MS);
            BEEP_Off();
            LED_All_On();
        }
    }
}

static void Handle_WaitCard(void)
{
    uint8_t card_id[CARD_ID_LEN];

    if ((g_tick_ms - g_last_blink_ms) >= WAIT_BLINK_PERIOD_MS)
    {
        LED_Yellow_Toggle();
        g_last_blink_ms = g_tick_ms;
    }

    if ((g_tick_ms - g_last_ui_ms) >= UI_REFRESH_MS)
    {
        UI_ShowWaitScreen(0U);
        g_last_ui_ms = g_tick_ms;
    }

    if (Key2_TakeLong())
    {
        Key2_BlockUntilRelease();
        LED_Yellow_Off();
        LED_Green_On();
        Beep_Long();
        System_State_GenerateTripID();
        Usart1_Printf("[FSM] Enter TRANSPORT, Trip=%s\r\n", System_State_GetTripID());
        App_EnterState(APP_STATE_TRANSPORT);
        return;
    }

    if (RFID_PollNewCard(card_id))
    {
        if (System_State_CheckCardExists(card_id))
        {
            LED_Yellow_Off();
            LED_Red_On();
            UI_ShowDuplicateInfo(card_id);
            Beep_Long();
            LED_Red_Off();
            LED_Yellow_On();
            g_last_blink_ms = g_tick_ms;
            return;
        }

        memcpy(g_pending_card_id, card_id, CARD_ID_LEN);
        System_State_SetPendingCard(g_pending_card_id);
        System_State_SetWarehouse(g_system_state.storage.current_warehouse);

        LED_All_Off();
        LED_Yellow_On();
        Beep_Short();
        App_EnterState(APP_STATE_SET_WAREHOUSE);
    }
}

static void Handle_SetWarehouse(void)
{
    uint8_t warehouse;

    if (Key2_TakeLong())
    {
        Key2_BlockUntilRelease();
        LED_Yellow_Off();
        LED_Green_On();
        Beep_Long();
        System_State_GenerateTripID();
        Usart1_Printf("[FSM] SetWarehouse -> TRANSPORT, Trip=%s\r\n",
            System_State_GetTripID());
        App_EnterState(APP_STATE_TRANSPORT);
        return;
    }

    if (Key1_TakeShort())
    {
        warehouse = g_system_state.storage.pending_warehouse;
        if (warehouse > 1U)
        {
            System_State_SetWarehouse((uint8_t)(warehouse - 1U));
            Beep_Short();
            UI_ShowSetWarehouse();
        }
    }

    if (Key3_TakeShort())
    {
        warehouse = g_system_state.storage.pending_warehouse;
        if (warehouse < 4U)
        {
            System_State_SetWarehouse((uint8_t)(warehouse + 1U));
            Beep_Short();
            UI_ShowSetWarehouse();
        }
    }

    if (Key2_TakeShort())
    {
        Beep_Long();

        if (System_State_AddCard(g_pending_card_id, g_system_state.storage.pending_warehouse))
        {
            Usart1_Printf("[FSM] Card added, WH=%d, Total=%d\r\n",
                g_system_state.storage.pending_warehouse,
                g_system_state.storage.stored_count);
        }
        else
        {
            Usart1_Printf("[FSM] Add card failed\r\n");
        }

        App_EnterState(APP_STATE_WAIT_CARD);
    }
}

static void Handle_Transport(void)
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

    if (!g_dht_ready)
    {
        g_dht_ready = (uint8_t)(DHT11_Init() == 0);
        if (g_dht_ready)
        {
            Usart1_Printf("[DHT11] Init OK\r\n");
        }
    }

    if ((g_tick_ms - g_last_sensor_ms) >= SENSOR_REFRESH_MS)
    {
        Transport_ReadTempHumidity(&temp, &humi);
        System_State_SetTransportTH(temp, humi);
        g_last_sensor_ms = g_tick_ms;
    }

    if (Key1_TakeShort())
    {
        g_transport_view = TRANSPORT_VIEW_TH;
        g_transport_need_clear = 1U;
        Usart1_Printf("[UI] Transport -> TH\r\n");
    }

    if (Key3_TakeShort())
    {
        char utc_date[16];
        char utc_time[16];
        char bj_date[16];
        char bj_time[16];

        g_transport_view = TRANSPORT_VIEW_GPS;
        g_transport_need_clear = 1U;
        GPS_FormatUtcDateTime(gps, utc_date, sizeof(utc_date), utc_time, sizeof(utc_time));
        GPS_FormatBeijingDateTime(gps, bj_date, sizeof(bj_date), bj_time, sizeof(bj_time));
        Usart1_Printf("[UI] Transport -> GPS\r\n");
        Usart1_Printf("[GPS-VIEW] valid=%d lat=%s lon=%s utc=%s %s bj=%s %s\r\n",
            gps->valid,
            gps->latitude,
            gps->longitude,
            utc_date,
            utc_time,
            bj_date,
            bj_time);
    }

    if (Key2_TakeLong())
    {
        Key2_BlockUntilRelease();
        LED_Green_Off();
        Beep_Long();
        Usart1_Printf("[FSM] Enter INBOUND\r\n");
        App_EnterState(APP_STATE_INBOUND);
        return;
    }

    if ((g_tick_ms - g_last_mqtt_upload_ms) >= MQTT_UPLOAD_PERIOD_MS)
    {
        MQTT_PublishTransportSnapshot();
        g_last_mqtt_upload_ms = g_tick_ms;
    }

    if (g_transport_need_clear || (g_tick_ms - g_last_ui_ms) >= UI_REFRESH_MS)
    {
        if (g_transport_view == TRANSPORT_VIEW_TH)
        {
            UI_ShowTransportTH();
        }
        else
        {
            UI_ShowTransportGPS();
        }
        g_last_ui_ms = g_tick_ms;
    }
}

static void Handle_Inbound(void)
{
    uint8_t card_id[CARD_ID_LEN];

    if (g_inbound_finished)
    {
        return;
    }

    if ((g_tick_ms - g_last_blink_ms) >= INBOUND_BLINK_PERIOD_MS)
    {
        LED_Yellow_Toggle();
        g_last_blink_ms = g_tick_ms;
    }

    if ((g_tick_ms - g_last_ui_ms) >= UI_REFRESH_MS)
    {
        UI_ShowInboundStatus(0U);
        g_last_ui_ms = g_tick_ms;
    }

    if (RFID_PollNewCard(card_id))
    {
        int index;

        index = Storage_FindCardIndex(card_id, 1U);
        if (index >= 0)
        {
            uint8_t wh;

            g_inbound_checked[index] = 1U;
            if (g_inbound_remaining > 0U)
            {
                g_inbound_remaining--;
            }

            wh = Storage_GetWarehouseByIndex((uint8_t)index);

            LED_Yellow_On();
            Beep_Short();
            LED_Yellow_Off();
            UI_ShowInboundMatch(card_id, wh);
            g_last_ui_ms = g_tick_ms;

            if (g_inbound_remaining == 0U)
            {
                g_inbound_finished = 1U;
                UI_ShowInboundFinished();
                BEEP_On();
                App_DelayMs(FINISH_BEEP_MS);
                BEEP_Off();
                LED_All_On();
            }
        }
        else
        {
            LED_Red_On();
            Beep_Long();
            LED_Red_Off();
            UI_ShowInboundMismatch(card_id);
            g_last_ui_ms = g_tick_ms;
        }
    }
}

int main(void)
{
    BSP_Init();
    KEY_Init();
    BEEP_Init();

    Usart1_Printf("\r\n========================================\r\n");
    Usart1_Printf("System Starting...\r\n");
    Usart1_Printf("========================================\r\n");

    System_State_Init();
    MFRC522_Init();
    GPS_Init();
    MN316_Init();

    g_dht_ready = (uint8_t)(DHT11_Init() == 0);
    Usart1_Printf("[DHT11] Init %s\r\n", g_dht_ready ? "OK" : "FAIL");

    OLED_Display_Init();
    Keys_ResetAll();

    App_EnterState(APP_STATE_WAIT_CARD);

    while (1)
    {
        Keys_UpdateAll(LOOP_PERIOD_MS);

        switch (g_app_state)
        {
            case APP_STATE_WAIT_CARD:
                Handle_WaitCard();
                break;

            case APP_STATE_SET_WAREHOUSE:
                Handle_SetWarehouse();
                break;

            case APP_STATE_TRANSPORT:
                Handle_Transport();
                break;

            case APP_STATE_INBOUND:
                Handle_Inbound();
                break;

            default:
                App_EnterState(APP_STATE_WAIT_CARD);
                break;
        }

        App_DelayMs(LOOP_PERIOD_MS);
    }
}
