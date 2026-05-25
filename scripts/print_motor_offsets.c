#include <stdio.h>
#include <stddef.h>
#include "foc_alg.h"

#define P(field) printf(#field " = 0x%zX\n", offsetof(Motor_HandleTypeDef, field))
#define PA(field) printf("MotorAlg." #field " = 0x%zX (total 0x%zX)\n", \
  offsetof(Motor_AlgTypeDef, field), \
  offsetof(Motor_HandleTypeDef, MotorAlg) + offsetof(Motor_AlgTypeDef, field))
#define PD(field) printf("MotorData." #field " = 0x%zX (total 0x%zX)\n", \
  offsetof(Motor_DataTypeDef, field), \
  offsetof(Motor_HandleTypeDef, MotorData) + offsetof(Motor_DataTypeDef, field))

int main(void) {
  printf("sizeof(Motor_HandleTypeDef) = 0x%zX\n", sizeof(Motor_HandleTypeDef));
  P(MotorConfig);
  P(MotorDrv);
  P(MotorAlg);
  P(MotorData);
  PA(Iq);
  PA(Velocity);
  PA(Velocity_flange);
  PA(angle);
  PA(angle_el);
  PD(Velocity_raw);
  return 0;
}
