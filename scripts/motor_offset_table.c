/* Compile with the same flags as firmware (see compile_commands.json) to get true offsets. */
#include <stddef.h>
#include <stdint.h>

#include "foc_alg.h"

#define EXPORT_OFF(name, expr) \
  __attribute__((used)) const uint32_t sym_off_##name = (uint32_t)(expr)

#define OFF_ALG(field) \
  EXPORT_OFF(MotorAlg_##field, \
             offsetof(Motor_HandleTypeDef, MotorAlg) + offsetof(Motor_AlgTypeDef, field))

#define OFF_DATA(field) \
  EXPORT_OFF(MotorData_##field, \
             offsetof(Motor_HandleTypeDef, MotorData) + offsetof(Motor_DataTypeDef, field))

#define OFF_CFG(field) \
  EXPORT_OFF(MotorConfig_##field, \
             offsetof(Motor_HandleTypeDef, MotorConfig) + offsetof(Motor_ConfigTypeDef, field))

#define OFF_PID(pid, field) \
  EXPORT_OFF(MotorAlg_##pid##_##field, \
             offsetof(Motor_HandleTypeDef, MotorAlg) + offsetof(Motor_AlgTypeDef, pid) + \
                 offsetof(PID_t, field))

EXPORT_OFF(MotorAlg_base, offsetof(Motor_HandleTypeDef, MotorAlg));
EXPORT_OFF(MotorData_base, offsetof(Motor_HandleTypeDef, MotorData));
EXPORT_OFF(MotorConfig_base, offsetof(Motor_HandleTypeDef, MotorConfig));

OFF_ALG(IA);
OFF_ALG(IB);
OFF_ALG(IC);
OFF_ALG(Ialpha);
OFF_ALG(Ibeta);
OFF_ALG(Iq);
OFF_ALG(Id);
OFF_ALG(UA);
OFF_ALG(UB);
OFF_ALG(UC);
OFF_ALG(Ualpha);
OFF_ALG(Ubeta);
OFF_ALG(Uq);
OFF_ALG(Ud);
OFF_ALG(angle);
OFF_ALG(last_angle);
OFF_ALG(angle_el);
OFF_ALG(angle_flange);
OFF_ALG(Velocity);
OFF_ALG(Velocity_flange);

OFF_PID(position_pid, error);
OFF_PID(position_pid, Output);
OFF_PID(velocity_pid, error);
OFF_PID(velocity_pid, Output);
OFF_PID(iq_pid, error);
OFF_PID(iq_pid, Output);
OFF_PID(id_pid, error);
OFF_PID(id_pid, Output);

OFF_DATA(Ibus);
OFF_DATA(Velocity_raw);
OFF_DATA(angle_all);

OFF_CFG(angle_el_zero);
