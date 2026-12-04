#pragma once
typedef void *TaskHandle_t;
TickType_t xTaskGetTickCount(void);
void vTaskDelay(unsigned);
UBaseType_t uxTaskGetStackHighWaterMark(void *);
int xTaskCreate(void (*)(void *), const char *, unsigned, void *, unsigned, void *);
void vTaskDelete(void *);
