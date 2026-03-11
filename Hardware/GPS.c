#include "GPS.h"
#include "Usart.h"
#include <string.h>
#include <stdio.h>

#define GPS_BUFFER_SIZE 256

static char GPS_Buffer[GPS_BUFFER_SIZE];
static uint16_t GPS_BufferIndex = 0;
static uint8_t GPS_LogNoFixShown = 0;
static GPS_Data_t GPS_Data;

static uint8_t GPS_IsLeapYear(uint16_t year)
{
    return (uint8_t)(((year % 4U) == 0U && (year % 100U) != 0U) || ((year % 400U) == 0U));
}

static uint8_t GPS_DaysInMonth(uint16_t year, uint8_t month)
{
    static const uint8_t days[] = {31U,28U,31U,30U,31U,30U,31U,31U,30U,31U,30U,31U};

    if (month == 2U && GPS_IsLeapYear(year))
    {
        return 29U;
    }

    if (month >= 1U && month <= 12U)
    {
        return days[month - 1U];
    }

    return 30U;
}

static void GPS_GetField(const char *line, uint8_t field_index, char *out, uint16_t out_size)
{
    uint16_t i;
    uint8_t current_field;
    uint16_t out_index;

    if (out == NULL || out_size == 0U)
    {
        return;
    }

    out[0] = '\0';
    current_field = 0U;

    for (i = 0U; ; i++)
    {
        char ch = line[i];

        if (current_field == field_index)
        {
            out_index = 0U;
            while (line[i] != ',' && line[i] != '\r' && line[i] != '\n' && line[i] != '\0')
            {
                if (out_index < (uint16_t)(out_size - 1U))
                {
                    out[out_index++] = line[i];
                }
                i++;
            }
            out[out_index] = '\0';
            return;
        }

        if (ch == '\0' || ch == '\r' || ch == '\n')
        {
            return;
        }

        if (ch == ',')
        {
            current_field++;
        }
    }
}

void GPS_Init(void)
{
    memset(&GPS_Data, 0, sizeof(GPS_Data));
    memset(GPS_Buffer, 0, sizeof(GPS_Buffer));
    GPS_BufferIndex = 0;
    GPS_LogNoFixShown = 0;
}

static void GPS_ParseRMC(char *line)
{
    char field[20];

    GPS_GetField(line, 1U, field, sizeof(field));
    strncpy(GPS_Data.time, field, sizeof(GPS_Data.time) - 1U);
    GPS_Data.time[sizeof(GPS_Data.time) - 1U] = '\0';

    GPS_GetField(line, 9U, field, sizeof(field));
    strncpy(GPS_Data.date, field, sizeof(GPS_Data.date) - 1U);
    GPS_Data.date[sizeof(GPS_Data.date) - 1U] = '\0';

    GPS_GetField(line, 2U, field, sizeof(field));
    GPS_Data.valid = (uint8_t)(strcmp(field, "A") == 0);

    GPS_GetField(line, 3U, field, sizeof(field));
    strncpy(GPS_Data.latitude, field, sizeof(GPS_Data.latitude) - 1U);
    GPS_Data.latitude[sizeof(GPS_Data.latitude) - 1U] = '\0';

    GPS_GetField(line, 5U, field, sizeof(field));
    strncpy(GPS_Data.longitude, field, sizeof(GPS_Data.longitude) - 1U);
    GPS_Data.longitude[sizeof(GPS_Data.longitude) - 1U] = '\0';

    if (GPS_Data.valid)
    {
        GPS_LogNoFixShown = 0;
    }
    else if (!GPS_LogNoFixShown)
    {
        GPS_LogNoFixShown = 1;
    }

    {
        char utc_date[16];
        char utc_time[16];
        char bj_date[16];
        char bj_time[16];

        GPS_FormatUtcDateTime(&GPS_Data, utc_date, sizeof(utc_date), utc_time, sizeof(utc_time));
        GPS_FormatBeijingDateTime(&GPS_Data, bj_date, sizeof(bj_date), bj_time, sizeof(bj_time));

        Usart1_Printf("[GPS-PARSE] valid=%d lat=%s lon=%s utc=%s %s bj=%s %s\r\n",
            GPS_Data.valid,
            GPS_Data.latitude[0] != '\0' ? GPS_Data.latitude : "(empty)",
            GPS_Data.longitude[0] != '\0' ? GPS_Data.longitude : "(empty)",
            utc_date,
            utc_time,
            bj_date,
            bj_time);
    }
}

void GPS_Process(void)
{
    uint8_t data;

    while (Usart2_ReadByte(&data))
    {
        if (GPS_BufferIndex < (GPS_BUFFER_SIZE - 1))
        {
            GPS_Buffer[GPS_BufferIndex++] = (char)data;
            GPS_Buffer[GPS_BufferIndex] = '\0';
        }
        else
        {
            GPS_BufferIndex = 0;
            memset(GPS_Buffer, 0, sizeof(GPS_Buffer));
            continue;
        }

        if (data != '\n')
        {
            continue;
        }

        if (strstr(GPS_Buffer, "$GPRMC") != NULL || strstr(GPS_Buffer, "$GNRMC") != NULL)
        {
            Usart1_Printf("[GPS-RAW] %s", GPS_Buffer);
            GPS_ParseRMC(GPS_Buffer);
        }

        GPS_BufferIndex = 0;
        memset(GPS_Buffer, 0, sizeof(GPS_Buffer));
    }
}

GPS_Data_t* GPS_GetData(void)
{
    return &GPS_Data;
}

void GPS_FormatUtcDateTime(const GPS_Data_t *data, char *date_buf, uint16_t date_size, char *time_buf, uint16_t time_size)
{
    if (date_buf != NULL && date_size > 0U)
    {
        if (data != NULL && strlen(data->date) >= 6U)
        {
            sprintf(date_buf, "20%c%c-%c%c-%c%c",
                data->date[4], data->date[5],
                data->date[2], data->date[3],
                data->date[0], data->date[1]);
        }
        else
        {
            strncpy(date_buf, "---- -- --", date_size - 1U);
            date_buf[date_size - 1U] = '\0';
        }
    }

    if (time_buf != NULL && time_size > 0U)
    {
        if (data != NULL && strlen(data->time) >= 6U)
        {
            sprintf(time_buf, "%c%c:%c%c:%c%c",
                data->time[0], data->time[1],
                data->time[2], data->time[3],
                data->time[4], data->time[5]);
        }
        else
        {
            strncpy(time_buf, "--:--:--", time_size - 1U);
            time_buf[time_size - 1U] = '\0';
        }
    }
}

void GPS_FormatBeijingDateTime(const GPS_Data_t *data, char *date_buf, uint16_t date_size, char *time_buf, uint16_t time_size)
{
    uint16_t year;
    uint8_t month;
    uint8_t day;
    uint8_t hour;
    uint8_t minute;
    uint8_t second;

    if (data == NULL || strlen(data->date) < 6U || strlen(data->time) < 6U)
    {
        if (date_buf != NULL && date_size > 0U)
        {
            strncpy(date_buf, "---- -- --", date_size - 1U);
            date_buf[date_size - 1U] = '\0';
        }
        if (time_buf != NULL && time_size > 0U)
        {
            strncpy(time_buf, "--:--:--", time_size - 1U);
            time_buf[time_size - 1U] = '\0';
        }
        return;
    }

    year = (uint16_t)(2000U + (uint16_t)((data->date[4] - '0') * 10U + (data->date[5] - '0')));
    month = (uint8_t)((data->date[2] - '0') * 10U + (data->date[3] - '0'));
    day = (uint8_t)((data->date[0] - '0') * 10U + (data->date[1] - '0'));
    hour = (uint8_t)((data->time[0] - '0') * 10U + (data->time[1] - '0'));
    minute = (uint8_t)((data->time[2] - '0') * 10U + (data->time[3] - '0'));
    second = (uint8_t)((data->time[4] - '0') * 10U + (data->time[5] - '0'));

    hour = (uint8_t)(hour + 8U);
    if (hour >= 24U)
    {
        hour = (uint8_t)(hour - 24U);
        day++;
        if (day > GPS_DaysInMonth(year, month))
        {
            day = 1U;
            month++;
            if (month > 12U)
            {
                month = 1U;
                year++;
            }
        }
    }

    if (date_buf != NULL && date_size > 0U)
    {
        sprintf(date_buf, "%04u-%02u-%02u", year, month, day);
    }
    if (time_buf != NULL && time_size > 0U)
    {
        sprintf(time_buf, "%02u:%02u:%02u", hour, minute, second);
    }
}
