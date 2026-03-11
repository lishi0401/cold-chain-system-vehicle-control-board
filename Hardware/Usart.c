#include "Usart.h"
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

#define USART2_RX_BUFFER_SIZE 256

static uint8_t Usart2_RxData = 0;
static uint8_t Usart2_RxFlag = 0;
static uint8_t Usart2_RxBuffer[USART2_RX_BUFFER_SIZE];
static volatile uint16_t Usart2_RxWriteIndex = 0;
static volatile uint16_t Usart2_RxReadIndex = 0;

static uint8_t Usart3_RxData = 0;
static uint8_t Usart3_RxFlag = 0;

void Usart1_Init(uint32_t baudrate) {}
void Usart2_Init(uint32_t baudrate) {}
void Usart3_Init(uint32_t baudrate) {}

void Usart_SendString(USART_TypeDef* USARTx, uint8_t *str, uint16_t len)
{
    uint16_t i;
    for (i = 0; i < len; i++)
    {
        USART_SendData(USARTx, str[i]);
        while (USART_GetFlagStatus(USARTx, USART_FLAG_TXE) == RESET)
        {
        }
    }
}

void Usart1_SendByte(uint8_t Byte)
{
    USART_SendData(USART1, Byte);
    while (USART_GetFlagStatus(USART1, USART_FLAG_TXE) == RESET);
}

void Usart1_SendArray(uint8_t *Array, uint16_t Length)
{
    uint16_t i;
    for (i = 0; i < Length; i++)
    {
        Usart1_SendByte(Array[i]);
    }
}

void Usart1_SendString(char *String)
{
    uint8_t i;
    for (i = 0; String[i] != '\0'; i++)
    {
        Usart1_SendByte(String[i]);
    }
}

int fputc(int ch, FILE *f)
{
    Usart1_SendByte(ch);
    return ch;
}

void Usart1_Printf(char *format, ...)
{
    char String[100];
    va_list arg;
    va_start(arg, format);
    vsprintf(String, format, arg);
    va_end(arg);
    Usart1_SendString(String);
}

void Usart2_SendByte(uint8_t Byte)
{
    USART_SendData(USART2, Byte);
    while (USART_GetFlagStatus(USART2, USART_FLAG_TXE) == RESET);
}

void Usart2_SendArray(uint8_t *Array, uint16_t Length)
{
    uint16_t i;
    for (i = 0; i < Length; i++)
    {
        Usart2_SendByte(Array[i]);
    }
}

void Usart2_SendString(char *String)
{
    uint8_t i;
    for (i = 0; String[i] != '\0'; i++)
    {
        Usart2_SendByte(String[i]);
    }
}

void Usart2_Printf(char *format, ...)
{
    char String[100];
    va_list arg;
    va_start(arg, format);
    vsprintf(String, format, arg);
    va_end(arg);
    Usart2_SendString(String);
}

void Usart3_SendByte(uint8_t Byte)
{
    USART_SendData(USART3, Byte);
    while (USART_GetFlagStatus(USART3, USART_FLAG_TXE) == RESET);
}

void Usart3_SendArray(uint8_t *Array, uint16_t Length)
{
    uint16_t i;
    for (i = 0; i < Length; i++)
    {
        Usart3_SendByte(Array[i]);
    }
}

void Usart3_SendString(char *String)
{
    uint8_t i;
    for (i = 0; String[i] != '\0'; i++)
    {
        Usart3_SendByte(String[i]);
    }
}

void Usart3_Printf(char *format, ...)
{
    char String[100];
    va_list arg;
    va_start(arg, format);
    vsprintf(String, format, arg);
    va_end(arg);
    Usart3_SendString(String);
}

uint8_t Usart2_ReadByte(uint8_t *data)
{
    if (Usart2_RxReadIndex != Usart2_RxWriteIndex)
    {
        *data = Usart2_RxBuffer[Usart2_RxReadIndex];
        Usart2_RxReadIndex = (Usart2_RxReadIndex + 1) % USART2_RX_BUFFER_SIZE;
        return 1;
    }
    return 0;
}

uint8_t Usart2_GetReceivedFlag(void)
{
    return Usart2_RxFlag;
}

uint8_t Usart2_GetRxData(void)
{
    return Usart2_RxData;
}

void Usart2_ClearReceivedFlag(void)
{
    Usart2_RxFlag = 0;
}

uint8_t Usart3_GetReceivedFlag(void)
{
    return Usart3_RxFlag;
}

uint8_t Usart3_GetRxData(void)
{
    return Usart3_RxData;
}

void Usart3_ClearReceivedFlag(void)
{
    Usart3_RxFlag = 0;
}

void USART1_IRQHandler(void)
{
    if (USART_GetITStatus(USART1, USART_IT_RXNE) != RESET)
    {
        USART_ClearFlag(USART1, USART_FLAG_RXNE);
    }
}

void USART2_IRQHandler(void)
{
    if (USART_GetITStatus(USART2, USART_IT_RXNE) != RESET)
    {
        uint8_t data = USART_ReceiveData(USART2);
        Usart2_RxBuffer[Usart2_RxWriteIndex] = data;
        Usart2_RxWriteIndex = (Usart2_RxWriteIndex + 1) % USART2_RX_BUFFER_SIZE;
        Usart2_RxData = data;
        Usart2_RxFlag = 1;
        USART_ClearFlag(USART2, USART_FLAG_RXNE);
    }
}
