#ifndef _MN316_H_
#define _MN316_H_

#include "stm32f10x.h"

#define REV_OK		0
#define REV_WAIT	1

#define MN316_RX_MAX	1024

#define MN316_USART		USART3
#define MN316_BAUDRATE	9600

#define SERVER_HOST		"47.112.120.143"
#define SERVER_PORT		"1883"
#define CLIENT_ID		"nb-iot_MN316_Client"

#define MQTT_TOPIC_MANIFEST  "/coldchain/manifest"
#define MQTT_TOPIC_CARD      "/coldchain/card"
#define MQTT_TOPIC_TRANSPORT "/coldchain/transport"

extern uint8_t MN316_Connected;

void MN316_Init(void);
void MN316_Clear(void);
void MN316_SendData(unsigned char *data, unsigned short len);
unsigned char *MN316_GetIPD(unsigned short timeOut);
_Bool MN316_SendCmdWithTimeout(char *cmd, char *res, unsigned short timeOut);

uint8_t MN316_PublishCard(const char *trip_id, const char *card_uuid, uint8_t warehouse);
uint8_t MN316_PublishManifest(const char *payload);
uint8_t MN316_PublishTransport(const char *trip_id, float temp, float humi,
                               const char *lon, const char *lat,
                               const char *date, const char *time, const char *address);
uint8_t MN316_IsConnected(void);

#endif
