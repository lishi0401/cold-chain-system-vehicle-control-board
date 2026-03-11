#ifndef __GPS_H
#define __GPS_H

#include "stm32f10x.h"

typedef struct {
    char longitude[15];
    char latitude[15];
    char time[10];
    char date[7];
    uint8_t valid;
} GPS_Data_t;

void GPS_Init(void);
void GPS_Process(void);
GPS_Data_t* GPS_GetData(void);
void GPS_FormatUtcDateTime(const GPS_Data_t *data, char *date_buf, uint16_t date_size, char *time_buf, uint16_t time_size);
void GPS_FormatBeijingDateTime(const GPS_Data_t *data, char *date_buf, uint16_t date_size, char *time_buf, uint16_t time_size);

#endif
