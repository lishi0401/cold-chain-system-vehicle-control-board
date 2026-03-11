#include "mn316.h"
#include "stm32f10x.h"
#include "Delay.h"
#include "Usart.h"
#include "cJSON.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#ifndef USE_WIFI
#define USE_WIFI 0
#endif

static unsigned char mn316_rx_buf[MN316_RX_MAX];
static unsigned short mn316_cnt = 0;
static unsigned short mn316_cntPre = 0;

static char mn316_cmd_buf[768];
static char mn316_topic_buf[128];
static char mn316_payload_buf[512];
static char mn316_hex_payload_buf[1537];
static char mn316_publish_cmd_buf[1700];

uint8_t ESP8266_INIT_OK = 0;
uint8_t MN316_Connected = 0;

#define MN316_MAX_RETRY_COUNT   3U
#define MN316_RETRY_INTERVAL_MS 50U

static _Bool MN316_SendCmdUntilAck(char *cmd, char *res);

static void MN316_BytesToHex(const unsigned char *src, unsigned short len, char *dst)
{
	static const char hex_table[] = "0123456789ABCDEF";
	unsigned short i;

	for(i = 0; i < len; i++)
	{
		dst[(unsigned short)(i * 2U)] = hex_table[(src[i] >> 4) & 0x0F];
		dst[(unsigned short)(i * 2U + 1U)] = hex_table[src[i] & 0x0F];
	}
	dst[(unsigned short)(len * 2U)] = '\0';
}

static uint8_t MN316_PublishPayloadHex(const char *topic, const char *payload)
{
	unsigned short payload_len;
	uint8_t ok;

	if(!MN316_Connected || topic == NULL || payload == NULL)
	{
		return 0U;
	}

	payload_len = (unsigned short)strlen(payload);
	if(payload_len > 768U)
	{
		DEBUG_LOG("MN316 payload too long: %d\r\n", payload_len);
		return 0U;
	}

	MN316_BytesToHex((const unsigned char *)payload, payload_len, mn316_hex_payload_buf);
	sprintf(mn316_publish_cmd_buf, "AT+MQTTPUB=\"%s\",0,0,0,%u,\"%s\"\r\n",
	        topic,
	        payload_len,
	        mn316_hex_payload_buf);
	ok = (uint8_t)(MN316_SendCmdUntilAck(mn316_publish_cmd_buf, "OK") == 0);
	return ok;
}

static void MN316_BestEffortCleanup(void)
{
	DEBUG_LOG("1.1 AT+MQTTDISC - Cleanup old MQTT connection\r\n");
	MN316_SendCmdWithTimeout("AT+MQTTDISC\r\n", "OK", 20);
	Delay_ms(500);

	DEBUG_LOG("1.2 AT+MQTTDEL - Cleanup old MQTT client\r\n");
	MN316_SendCmdWithTimeout("AT+MQTTDEL\r\n", "OK", 20);
	Delay_ms(500);
}

static _Bool MN316_SendCmdUntilAck(char *cmd, char *res)
{
	unsigned char retry = 0;

	for(retry = 0; retry < MN316_MAX_RETRY_COUNT; retry++)
	{
		if(MN316_SendCmdWithTimeout(cmd, res, 10) == 0)
		{
			return 0;
		}

		if((retry + 1U) < MN316_MAX_RETRY_COUNT)
		{
			Delay_ms(MN316_RETRY_INTERVAL_MS);
		}
	}

	DEBUG_LOG("MN316 command failed after %d retries: %s", MN316_MAX_RETRY_COUNT, cmd);
	if(cmd[strlen(cmd) - 1] != '\n')
	{
		DEBUG_LOG("\r\n");
	}

	return 1;
}

void MN316_Clear(void)
{
	memset(mn316_rx_buf, 0, sizeof(mn316_rx_buf));
	mn316_cnt = 0;
	mn316_cntPre = 0;
}

_Bool MN316_WaitRecive(void)
{
	if(mn316_cnt == 0)
		return REV_WAIT;
		
	if(mn316_cnt == mn316_cntPre)
	{
		return REV_OK;
	}
		
	mn316_cntPre = mn316_cnt;
	return REV_WAIT;
}

_Bool MN316_SendCmdWithTimeout(char *cmd, char *res, unsigned short timeOut)
{
	MN316_Clear();
	Usart_SendString(MN316_USART, (unsigned char *)cmd, strlen((const char *)cmd));
	Delay_ms(10);
	
	while(timeOut--)
	{
		if(mn316_cnt > 0)
		{
			if(mn316_cnt < MN316_RX_MAX)
				mn316_rx_buf[mn316_cnt] = '\0';
		DEBUG_LOG("MN316 Response: %s (len: %d)", mn316_rx_buf, mn316_cnt);
			if(strstr((const char *)mn316_rx_buf, res) != NULL)
			{
				MN316_Clear();
				return 0;
			}
			if(strstr((const char *)mn316_rx_buf, "ERROR") != NULL)
				break;
		}
		
		Delay_ms(10);
	}
	
	if(mn316_cnt > 0 && mn316_cnt < MN316_RX_MAX)
	{
		mn316_rx_buf[mn316_cnt] = '\0';
		DEBUG_LOG("MN316 timeout, last response: %s\r\n", mn316_rx_buf);
	}
	else
	{
		DEBUG_LOG("MN316 timeout, no response for cmd: %s", cmd);
		if(cmd[strlen(cmd) - 1] != '\n')
		{
			DEBUG_LOG("\r\n");
		}
	}
	
	return 1;
}

_Bool MN316_SendCmd(char *cmd, char *res)
{
	return MN316_SendCmdWithTimeout(cmd, res, 200);
}

static _Bool MN316_WaitModuleReady(unsigned short timeout_ms)
{
	unsigned short elapsed = 0;
	
	MN316_Clear();
	DEBUG_LOG("MN316_WaitModuleReady: Waiting for module ready...\r\n");
	
	while(elapsed < timeout_ms)
	{
		if(mn316_cnt > 0)
		{
			if(mn316_cnt < MN316_RX_MAX)
				mn316_rx_buf[mn316_cnt] = '\0';
			
			if(strstr((char *)mn316_rx_buf, "MODULE_READY") != NULL ||
			   strstr((char *)mn316_rx_buf, "^SIMST:1") != NULL)
			{
				DEBUG_LOG("MN316_WaitModuleReady: Module is ready, URC: %s\r\n", mn316_rx_buf);
				MN316_Clear();
				return 0;
			}
		}
		
		Delay_ms(100);
		elapsed += 100;
	}
	
	DEBUG_LOG("MN316_WaitModuleReady: Timeout, module may not be ready yet\r\n");
	return 1;
}

static unsigned short MN316_MqttDecodeRemainingLength(const unsigned char *data, unsigned short len, unsigned short *remain_len)
{
	unsigned short multiplier = 1;
	unsigned short value = 0;
	unsigned short i = 0;

	for(i = 1; i < len && i <= 4; i++)
	{
		unsigned char encoded = data[i];
		value += (encoded & 0x7F) * multiplier;
		if((encoded & 0x80) == 0)
		{
			*remain_len = value;
			return i;
		}
		multiplier *= 128;
	}

	return 0;
}

void MN316_SendData(unsigned char *data, unsigned short len)
{
	unsigned short i;
	unsigned short remain_len = 0;
	unsigned short rl_last_index = 0;
	unsigned short vh_start = 0;
	unsigned short topic_len = 0;
	unsigned short payload_start = 0;
	unsigned short payload_len = 0;
	unsigned char qos = 0;
	
	if(len < 5) return;
	
	if((data[0] & 0xF0) != 0x30) return;

	rl_last_index = MN316_MqttDecodeRemainingLength(data, len, &remain_len);
	if(rl_last_index == 0) return;
	vh_start = rl_last_index + 1;
	if(vh_start + 2 > len) return;

	qos = (data[0] & 0x06) >> 1;

	topic_len = ((unsigned short)data[vh_start] << 8) | data[vh_start + 1];
	if(topic_len == 0 || topic_len > 127) return;
	if(vh_start + 2 + topic_len > len) return;

	for(i = 0; i < topic_len && i < 127; i++)
	{
		mn316_topic_buf[i] = data[vh_start + 2 + i];
	}
	mn316_topic_buf[i] = '\0';

	payload_start = vh_start + 2 + topic_len;
	if(qos != 0)
	{
		if(payload_start + 2 > len) return;
		payload_start += 2;
	}
	if(payload_start > len) return;

	payload_len = len - payload_start;
	if(payload_len > 511) payload_len = 511;

	{
		unsigned short j = 0;
		for(i = 0; i < payload_len && j < 500; i++)
		{
			unsigned char c = data[payload_start + i];
			if(c >= 32 && c < 127 && c != '"' && c != '\\')
			{
				mn316_payload_buf[j++] = c;
			}
			else if(c == '"')
			{
				mn316_payload_buf[j++] = '\\';
				mn316_payload_buf[j++] = '"';
			}
			else if(c == '\\')
			{
				mn316_payload_buf[j++] = '\\';
				mn316_payload_buf[j++] = '\\';
			}
			else
			{
				sprintf(&mn316_payload_buf[j], "\\x%02X", c);
				j += 4;
			}
		}
		mn316_payload_buf[j] = '\0';
	}

	MN316_Clear();
	sprintf(mn316_cmd_buf, "AT+MQTTPUB=\"%s\",0,0,0,0,\"%s\"\r\n", mn316_topic_buf, mn316_payload_buf);
	if(!MN316_SendCmd(mn316_cmd_buf, "OK"))
		Delay_ms(100);
}

unsigned char *MN316_GetIPD(unsigned short timeOut)
{
	char *ptrIPD = NULL;
	unsigned char *result = NULL;
	
	do
	{
		if(MN316_WaitRecive() == REV_OK)
		{
			DEBUG_LOG("MN316_GetIPD: Received raw data: %s", mn316_rx_buf);
			
			ptrIPD = strstr((char *)mn316_rx_buf, "+MQTTPUBLISH:");
			if(ptrIPD != NULL)
			{
				char *json_start = strchr(ptrIPD, '{');
				if(json_start != NULL)
				{
					char *json_end = strrchr(json_start, '}');
					if(json_end != NULL)
					{
						static char temp_json[512];
						int json_len = json_end - json_start + 1;
						if(json_len < sizeof(temp_json))
						{
							memcpy(temp_json, json_start, json_len);
							temp_json[json_len] = '\0';
							DEBUG_LOG("MN316_GetIPD: Found complete JSON: %s", temp_json);
							MN316_Clear();
							return (unsigned char *)temp_json;
						}
					}
				}
			}
			else if(strstr((char *)mn316_rx_buf, "+MQTTSUBACK:") != NULL)
			{
				DEBUG_LOG("MN316_GetIPD: Received MQTT SUBACK");
				MN316_Clear();
			}
			else if(strstr((char *)mn316_rx_buf, "OK") != NULL)
			{
				DEBUG_LOG("MN316_GetIPD: Received OK response");
				MN316_Clear();
			}
			else if(strstr((char *)mn316_rx_buf, "ERROR") != NULL)
			{
				DEBUG_LOG("MN316_GetIPD: Received ERROR response");
				MN316_Clear();
			}
			else if(mn316_cnt > 0)
			{
				DEBUG_LOG("MN316_GetIPD: Received unknown data, clearing buffer");
				MN316_Clear();
			}
		}
		Delay_ms(5);
		timeOut--;
	} while(timeOut > 0);
	
	return NULL;
}

void MN316_Init(void)
{
	char cfgCmd[256];

	MN316_Clear();
	MN316_Connected = 0;
	ESP8266_INIT_OK = 0;

	DEBUG_LOG("1. AT - Test MCU-MN316 communication\r\n");
	DEBUG_LOG("Sending: AT\\r\\n\r\n");
	if(MN316_SendCmdUntilAck("AT\r\n", "OK") != 0)
	{
		DEBUG_LOG("MN316 init failed on AT\r\n");
		return;
	}

	MN316_BestEffortCleanup();

	Delay_ms(1000);
	DEBUG_LOG("2. AT+MQTTCFG - Configure MQTT parameters\r\n");
	sprintf(cfgCmd, "AT+MQTTCFG=\"%s\",%s,\"%s\",60,\"\",\"\",1\r\n",
					SERVER_HOST, SERVER_PORT, CLIENT_ID);
	if(MN316_SendCmdUntilAck(cfgCmd, "OK") != 0)
	{
		DEBUG_LOG("MN316 init failed on MQTTCFG\r\n");
		return;
	}
	DEBUG_LOG("MN316 MQTTCFG success\r\n");
	Delay_ms(1000);
	DEBUG_LOG("3. AT+MQTTOPEN - Connect to MQTT server\r\n");
	if(MN316_SendCmdUntilAck("AT+MQTTOPEN=0,0,0,0,0,\"\",\"\"\r\n", "OK") != 0)
	{
		DEBUG_LOG("MN316 init failed on MQTTOPEN\r\n");
		return;
	}
	DEBUG_LOG("MN316 MQTTOPEN success\r\n");
	ESP8266_INIT_OK = 1;
	MN316_Connected = 1;
	DEBUG_LOG("4. MN316 Init OK - MQTT connected\r\n");
	DEBUG_LOG("MN316 initialization [OK]\r\n");
}

uint8_t MN316_IsConnected(void)
{
	return MN316_Connected;
}

uint8_t MN316_PublishCard(const char *trip_id, const char *card_uuid, uint8_t warehouse)
{
	cJSON *root;
	char *payload;
	uint8_t ok;
	
	if(!MN316_Connected) return 0U;
	
	root = cJSON_CreateObject();
	if(root == NULL)
	{
		DEBUG_LOG("MQTT Publish Card JSON create failed\r\n");
		return 0U;
	}

	cJSON_AddStringToObject(root, "trip_id", trip_id != NULL ? trip_id : "");
	cJSON_AddStringToObject(root, "card_uuid", card_uuid != NULL ? card_uuid : "");
	cJSON_AddNumberToObject(root, "warehouse", warehouse);
	payload = cJSON_PrintBuffered(root, 128, 0);
	cJSON_Delete(root);
	if(payload == NULL)
	{
		DEBUG_LOG("MQTT Publish Card JSON print failed\r\n");
		return 0U;
	}
	
	DEBUG_LOG("MQTT Publish Card: %s", payload);
	ok = MN316_PublishPayloadHex(MQTT_TOPIC_CARD, payload);
	free(payload);
	if(!ok)
	{
		DEBUG_LOG("MQTT Publish Card failed\r\n");
	}
	return ok;
}

uint8_t MN316_PublishManifest(const char *payload)
{
	uint8_t ok;

	if(!MN316_Connected || payload == NULL) return 0U;

	DEBUG_LOG("MQTT Publish Manifest: %s", payload);
	ok = MN316_PublishPayloadHex(MQTT_TOPIC_MANIFEST, payload);
	if(!ok)
	{
		DEBUG_LOG("MQTT Publish Manifest failed\r\n");
	}
	return ok;
}

uint8_t MN316_PublishTransport(const char *trip_id, float temp, float humi,
                               const char *lon, const char *lat,
                               const char *date, const char *time, const char *address)
{
	cJSON *root;
	char *payload;
	uint8_t ok;
	
	if(!MN316_Connected) return 0U;
	
	root = cJSON_CreateObject();
	if(root == NULL)
	{
		DEBUG_LOG("MQTT Publish Transport JSON create failed\r\n");
		return 0U;
	}

	cJSON_AddStringToObject(root, "trip_id", trip_id != NULL ? trip_id : "");
	cJSON_AddNumberToObject(root, "temp", temp);
	cJSON_AddNumberToObject(root, "humi", humi);
	cJSON_AddStringToObject(root, "lon", lon != NULL ? lon : "");
	cJSON_AddStringToObject(root, "lat", lat != NULL ? lat : "");
	cJSON_AddStringToObject(root, "date", date != NULL ? date : "");
	cJSON_AddStringToObject(root, "time", time != NULL ? time : "");
	cJSON_AddStringToObject(root, "address", address != NULL ? address : "");
	payload = cJSON_PrintBuffered(root, 192, 0);
	cJSON_Delete(root);
	if(payload == NULL)
	{
		DEBUG_LOG("MQTT Publish Transport JSON print failed\r\n");
		return 0U;
	}
	
	DEBUG_LOG("MQTT Publish Transport: %s", payload);
	ok = MN316_PublishPayloadHex(MQTT_TOPIC_TRANSPORT, payload);
	free(payload);
	if(!ok)
	{
		DEBUG_LOG("MQTT Publish Transport failed\r\n");
	}
	return ok;
}

void USART3_IRQHandler(void)
{
	if(USART_GetITStatus(USART3, USART_IT_RXNE) != RESET)
	{
		if(mn316_cnt >= sizeof(mn316_rx_buf)) mn316_cnt = 0;
		mn316_rx_buf[mn316_cnt++] = USART3->DR;
		
		USART_ClearFlag(USART3, USART_FLAG_RXNE);
	}
}
