/* add user code begin Header */
/**
  ******************************************************************************
  * File Name          : freertos_app.c
  * Description        : Code for freertos applications
  */
/* add user code end Header */

/* Includes ------------------------------------------------------------------*/
#include "freertos_app.h"

/* private includes ----------------------------------------------------------*/
/* add user code begin private includes */

/* add user code end private includes */

/* private typedef -----------------------------------------------------------*/
/* add user code begin private typedef */

/* add user code end private typedef */

/* private define ------------------------------------------------------------*/
/* add user code begin private define */

/* add user code end private define */

/* private macro -------------------------------------------------------------*/
/* add user code begin private macro */

/* add user code end private macro */

/* private variables ---------------------------------------------------------*/
/* add user code begin private variables */

/* add user code end private variables */

/* private function prototypes --------------------------------------------*/
/* add user code begin function prototypes */

/* add user code end function prototypes */

/* private user code ---------------------------------------------------------*/
/* add user code begin 0 */

/* add user code end 0 */

/* task handler */
TaskHandle_t UI_Task_handle;
TaskHandle_t Powerdown_Task_handle;
TaskHandle_t Button_Task_handle;
TaskHandle_t SW6306_Task_handle;
TaskHandle_t Load_Task_handle;
TaskHandle_t Watchdog_Task_handle;
TaskHandle_t Sensor_Task_handle;
/* variables for task tcb and stack */
StackType_t my_task01_stack[1280];
StackType_t my_task02_stack[256];
StackType_t my_task03_stack[128];
StackType_t my_task04_stack[256];
StackType_t my_task05_stack[256];
StackType_t my_task06_stack[128];
StackType_t my_task07_stack[256];
StaticTask_t my_task01_buffer;
StaticTask_t my_task02_buffer;
StaticTask_t my_task03_buffer;
StaticTask_t my_task04_buffer;
StaticTask_t my_task05_buffer;
StaticTask_t my_task06_buffer;
StaticTask_t my_task07_buffer;

/* mutex handler */
SemaphoreHandle_t mutex_i2c_handle;
SemaphoreHandle_t mutex_gspi_handle;
SemaphoreHandle_t mutex_fspi_handle;
/* the variable used to hold the mutex's data structure */
StaticSemaphore_t my_mutex01_buffer;
StaticSemaphore_t my_mutex02_buffer;
StaticSemaphore_t my_mutex03_buffer;

/* Idle task control block and stack */
static StackType_t idle_task_stack[configMINIMAL_STACK_SIZE];
static StackType_t timer_task_stack[configTIMER_TASK_STACK_DEPTH];

static StaticTask_t idle_task_tcb;
static StaticTask_t timer_task_tcb;

/* External Idle and Timer task static memory allocation functions */
extern void vApplicationGetIdleTaskMemory( StaticTask_t ** ppxIdleTaskTCBBuffer, StackType_t ** ppxIdleTaskStackBuffer, uint32_t *pulIdleTaskStackSize );
extern void vApplicationGetTimerTaskMemory( StaticTask_t ** ppxTimerTaskTCBBuffer, StackType_t ** ppxTimerTaskStackBuffer, uint32_t * pulTimerTaskStackSize );

/*
  vApplicationGetIdleTaskMemory gets called when configSUPPORT_STATIC_ALLOCATION
  equals to 1 and is required for static memory allocation support.
*/
void vApplicationGetIdleTaskMemory( StaticTask_t ** ppxIdleTaskTCBBuffer, StackType_t ** ppxIdleTaskStackBuffer, uint32_t *pulIdleTaskStackSize )
{
  *ppxIdleTaskTCBBuffer = &idle_task_tcb;
  *ppxIdleTaskStackBuffer = &idle_task_stack[0];
  *pulIdleTaskStackSize = (uint32_t)configMINIMAL_STACK_SIZE;
}
/*
  vApplicationGetTimerTaskMemory gets called when configSUPPORT_STATIC_ALLOCATION
  equals to 1 and is required for static memory allocation support.
*/
void vApplicationGetTimerTaskMemory( StaticTask_t ** ppxTimerTaskTCBBuffer, StackType_t ** ppxTimerTaskStackBuffer, uint32_t * pulTimerTaskStackSize )
{
  *ppxTimerTaskTCBBuffer = &timer_task_tcb;
  *ppxTimerTaskStackBuffer = &timer_task_stack[0];
  *pulTimerTaskStackSize = (uint32_t)configTIMER_TASK_STACK_DEPTH;
}

void vApplicationIdleHook( void )
{
  /* vApplicationIdleHook() will only be called if configUSE_IDLE_HOOK is set
   to 1 in FreeRTOSConfig.h. It will be called on each iteration of the idle
   task. It is essential that code added to this hook function never attempts
   to block in any way (for example, call xQueueReceive() with a block time
   specified, or call vTaskDelay()). If the application makes use of the
   vTaskDelete() API function (as this demo application does) then it is also
   important that vApplicationIdleHook() is permitted to return to its calling
   function, because it is the responsibility of the idle task to clean up
   memory allocated by the kernel to any task that has since been deleted. */
   
/* add user code begin vApplicationIdleHook */
    __WFI();
/* add user code end vApplicationIdleHook */
}

/* add user code begin 1 */

/* add user code end 1 */

/**
  * @brief  initializes all task.
  * @param  none
  * @retval none
  */
void freertos_task_create(void)
{
  /* create the UI_Task task by static */
  UI_Task_handle = xTaskCreateStatic(ui_task,
                                       "UI_Task",
                                       1280,
                                       NULL,
                                       12,
                                       my_task01_stack,
                                       &my_task01_buffer);

  /* create the Powerdown_Task task by static */
  Powerdown_Task_handle = xTaskCreateStatic(powerdown_task,
                                       "Powerdown_Task",
                                       256,
                                       NULL,
                                       14,
                                       my_task02_stack,
                                       &my_task02_buffer);

  /* create the Button_Task task by static */
  Button_Task_handle = xTaskCreateStatic(button_task,
                                       "Button_Task",
                                       128,
                                       NULL,
                                       14,
                                       my_task03_stack,
                                       &my_task03_buffer);

  /* create the SW6306_Task task by static */
  SW6306_Task_handle = xTaskCreateStatic(sw6306_task,
                                       "SW6306_Task",
                                       256,
                                       NULL,
                                       13,
                                       my_task04_stack,
                                       &my_task04_buffer);

  /* create the Load_Task task by static */
  Load_Task_handle = xTaskCreateStatic(load_task,
                                       "Load_Task",
                                       256,
                                       NULL,
                                       11,
                                       my_task05_stack,
                                       &my_task05_buffer);

  /* create the Watchdog_Task task by static */
  Watchdog_Task_handle = xTaskCreateStatic(watchdog_task,
                                       "Watchdog_Task",
                                       128,
                                       NULL,
                                       15,
                                       my_task06_stack,
                                       &my_task06_buffer);

  /* create the Sensor_Task task by static */
  Sensor_Task_handle = xTaskCreateStatic(sensor_task,
                                       "Sensor_Task",
                                       256,
                                       NULL,
                                       12,
                                       my_task07_stack,
                                       &my_task07_buffer);
}

/**
  * @brief  initializes all semaphore.
  * @param  none
  * @retval none
  */
void freertos_semaphore_create(void)
{
  /* Create the mutex_i2c by static */
  mutex_i2c_handle = xSemaphoreCreateMutexStatic(&my_mutex01_buffer);

  /* Create the mutex_gspi by static */
  mutex_gspi_handle = xSemaphoreCreateMutexStatic(&my_mutex02_buffer);

  /* Create the mutex_fspi by static */
  mutex_fspi_handle = xSemaphoreCreateMutexStatic(&my_mutex03_buffer);
}

/**
  * @brief  freertos init and begin run.
  * @param  none
  * @retval none
  */
void wk_freertos_init(void)
{
  /* add user code begin freertos_init 0 */

  /* add user code end freertos_init 0 */

  /* enter critical */
  taskENTER_CRITICAL();

  freertos_semaphore_create();
  freertos_task_create();
	
  /* add user code begin freertos_init 1 */
    
  /* add user code end freertos_init 1 */

  /* exit critical */
  taskEXIT_CRITICAL();

  /* start scheduler */
  vTaskStartScheduler();
}

/**
  * @brief UI_Task function.
  * @param  none
  * @retval none
  */
__WEAK void ui_task(void *pvParameters)
{
  /* add user code begin ui_task 0 */

  /* add user code end ui_task 0 */

  /* add user code begin ui_task 2 */

  /* add user code end ui_task 2 */

  /* Infinite loop */
  while(1)
  {
  /* add user code begin ui_task 1 */

    vTaskDelay(1);

  /* add user code end ui_task 1 */
  }
}

/**
  * @brief Powerdown_Task function.
  * @param  none
  * @retval none
  */
__WEAK void powerdown_task(void *pvParameters)
{
  /* add user code begin powerdown_task 0 */

  /* add user code end powerdown_task 0 */

  /* add user code begin powerdown_task 2 */

  /* add user code end powerdown_task 2 */

  /* Infinite loop */
  while(1)
  {
  /* add user code begin powerdown_task 1 */

    vTaskDelay(1);

  /* add user code end powerdown_task 1 */
  }
}

/**
  * @brief Button_Task function.
  * @param  none
  * @retval none
  */
__WEAK void button_task(void *pvParameters)
{
  /* add user code begin button_task 0 */

  /* add user code end button_task 0 */

  /* add user code begin button_task 2 */

  /* add user code end button_task 2 */

  /* Infinite loop */
  while(1)
  {
  /* add user code begin button_task 1 */

    vTaskDelay(1);

  /* add user code end button_task 1 */
  }
}

/**
  * @brief SW6306_Task function.
  * @param  none
  * @retval none
  */
__WEAK void sw6306_task(void *pvParameters)
{
  /* add user code begin sw6306_task 0 */

  /* add user code end sw6306_task 0 */

  /* add user code begin sw6306_task 2 */

  /* add user code end sw6306_task 2 */

  /* Infinite loop */
  while(1)
  {
  /* add user code begin sw6306_task 1 */

    vTaskDelay(1);

  /* add user code end sw6306_task 1 */
  }
}

/**
  * @brief Load_Task function.
  * @param  none
  * @retval none
  */
__WEAK void load_task(void *pvParameters)
{
  /* add user code begin load_task 0 */

  /* add user code end load_task 0 */

  /* add user code begin load_task 2 */

  /* add user code end load_task 2 */

  /* Infinite loop */
  while(1)
  {
  /* add user code begin load_task 1 */

    vTaskDelay(1);

  /* add user code end load_task 1 */
  }
}

/**
  * @brief Watchdog_Task function.
  * @param  none
  * @retval none
  */
__WEAK void watchdog_task(void *pvParameters)
{
  /* add user code begin watchdog_task 0 */

  /* add user code end watchdog_task 0 */

  /* add user code begin watchdog_task 2 */

  /* add user code end watchdog_task 2 */

  /* Infinite loop */
  while(1)
  {
  /* add user code begin watchdog_task 1 */

    vTaskDelay(1);

  /* add user code end watchdog_task 1 */
  }
}

/**
  * @brief Sensor_Task function.
  * @param  none
  * @retval none
  */
__WEAK void sensor_task(void *pvParameters)
{
  /* add user code begin sensor_task 0 */

  /* add user code end sensor_task 0 */

  /* add user code begin sensor_task 2 */

  /* add user code end sensor_task 2 */

  /* Infinite loop */
  while(1)
  {
  /* add user code begin sensor_task 1 */

    vTaskDelay(1);

  /* add user code end sensor_task 1 */
  }
}

/* add user code begin 2 */

/* add user code end 2 */

