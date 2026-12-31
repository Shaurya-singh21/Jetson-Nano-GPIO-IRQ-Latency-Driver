/* USER CODE BEGIN Header */
/* USER CODE END Header */
#include "main.h"
#include "tim.h"
#include "usart.h"
#include "gpio.h"

/* USER CODE BEGIN Includes */
#include <stdio.h>
#include <string.h>
/* USER CODE END Includes */

/* USER CODE BEGIN PV */
static volatile uint32_t target_edges;
static volatile uint32_t sent_edges;
static volatile uint8_t  pin_low;
static volatile uint8_t  active;
static volatile uint8_t  done;
/* USER CODE END PV */

void SystemClock_Config(void);

/* USER CODE BEGIN 0 */
static void uart_puts(const char *s)
{
  HAL_UART_Transmit(&huart2, (const uint8_t *)s, (uint16_t)strlen(s), 200);
}

static void start_burst(uint32_t edges, uint32_t hz)
{
  char buf[48];

  if (hz == 0U || hz > 500000U) {
    uart_puts("bad hz\r\n");
    return;
  }

  if (active) {
    uart_puts("busy\r\n");
    return;
  }

  HAL_GPIO_WritePin(stimulus_op_GPIO_Port, stimulus_op_Pin, GPIO_PIN_SET);
  pin_low      = 0;
  sent_edges   = 0;
  target_edges = edges;
  done         = 0;
  active       = 1;

  /* TIM2 runs at 1 MHz (PSC=15 @ 16 MHz HSI): half-period in us = 500000 / hz */
  __HAL_TIM_SET_AUTORELOAD(&htim2, (500000U / hz) - 1U);
  __HAL_TIM_SET_COUNTER(&htim2, 0);
  __HAL_TIM_CLEAR_FLAG(&htim2, TIM_FLAG_UPDATE);

  snprintf(buf, sizeof(buf), "run %lu @ %luHz\r\n",
           (unsigned long)edges, (unsigned long)hz);
  uart_puts(buf);

  HAL_GPIO_WritePin(led_GPIO_Port, led_Pin, GPIO_PIN_SET);
  HAL_TIM_Base_Start_IT(&htim2);
}

static void stop_burst(void)
{
  char buf[32];

  if (!active)
    return;

  HAL_TIM_Base_Stop_IT(&htim2);
  HAL_GPIO_WritePin(stimulus_op_GPIO_Port, stimulus_op_Pin, GPIO_PIN_SET);
  HAL_GPIO_WritePin(led_GPIO_Port, led_Pin, GPIO_PIN_RESET);

  active  = 0;
  pin_low = 0;
  done    = 0;

  snprintf(buf, sizeof(buf), "stop @ %lu\r\n", (unsigned long)sent_edges);
  uart_puts(buf);
}
/* USER CODE END 0 */

int main(void)
{
  HAL_Init();
  SystemClock_Config();

  MX_GPIO_Init();
  MX_TIM2_Init();
  MX_USART2_UART_Init();

  /* USER CODE BEGIN 2 */
  uint8_t cmd;
  char buf[32];
  uart_puts("1:100@500 2:1k@500 3:10k@500 4:10.1k@500 5:10k@1k s:stop\r\n");
  /* USER CODE END 2 */

  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */
    /* USER CODE BEGIN 3 */
    if (done) {
      done = 0;
      snprintf(buf, sizeof(buf), "done %lu\r\n", (unsigned long)sent_edges);
      uart_puts(buf);
    }

    HAL_StatusTypeDef st = HAL_UART_Receive(&huart2, &cmd, 1, 50);
    if (st == HAL_OK) {
      switch (cmd) {
        case '1': start_burst(100U,   500U);  break;
        case '2': start_burst(1000U,  500U);  break;
        case '3': start_burst(10000U, 500U);  break;
        case '4': start_burst(10100U, 500U);  break;
        case '5': start_burst(10000U, 1000U); break;
        case 's': stop_burst();               break;
        default: break;
      }
    } else if (st == HAL_ERROR) {
      __HAL_UART_CLEAR_OREFLAG(&huart2);
    }
  }
  /* USER CODE END 3 */
}

void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  __HAL_RCC_PWR_CLK_ENABLE();
  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE3);

  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSI;
  RCC_OscInitStruct.HSIState = RCC_HSI_ON;
  RCC_OscInitStruct.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_NONE;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
    Error_Handler();

  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK
                              | RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_HSI;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV1;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;
  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_0) != HAL_OK)
    Error_Handler();
}

/* USER CODE BEGIN 4 */
void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *htim)
{
  if (htim->Instance != TIM2)
    return;

  if (!pin_low) {
    /* falling edge: pull low and count it */
    HAL_GPIO_WritePin(stimulus_op_GPIO_Port, stimulus_op_Pin, GPIO_PIN_RESET);
    pin_low = 1;
    sent_edges++;
  } else {
    HAL_GPIO_WritePin(stimulus_op_GPIO_Port, stimulus_op_Pin, GPIO_PIN_SET);
    pin_low = 0;

    if (sent_edges >= target_edges) {
      HAL_TIM_Base_Stop_IT(&htim2);
      active = 0;
      done   = 1;
      HAL_GPIO_WritePin(led_GPIO_Port, led_Pin, GPIO_PIN_RESET);
    }
  }
}
/* USER CODE END 4 */

void Error_Handler(void)
{
  __disable_irq();
  while (1) {}
}
