/** Compile with arm-none-eabi-gcc; nm parses symbol values as field offsets. */
#include <stddef.h>

#include "FOC/foc_alg.h"

#define EXPORT_OFF(sym, val) \
  __attribute__((used)) const uint32_t sym = (unsigned)(val)

#define OFFA(field) \
  EXPORT_OFF(off_motor_MotorAlg_##field, \
             offsetof(Motor_HandleTypeDef, MotorAlg) + offsetof(Motor_AlgTypeDef, field))

#define OFFD(field) \
  EXPORT_OFF(off_motor_MotorData_##field, \
             offsetof(Motor_HandleTypeDef, MotorData) + offsetof(Motor_DataTypeDef, field))

#define OFFC(field) \
  EXPORT_OFF(off_motor_MotorConfig_##field, \
             offsetof(Motor_HandleTypeDef, MotorConfig) + \
                 offsetof(Motor_ConfigTypeDef, field))

#define OFFP(pid, field) \
  EXPORT_OFF(off_motor_MotorAlg_##pid##_##field, \
             offsetof(Motor_HandleTypeDef, MotorAlg) + offsetof(Motor_AlgTypeDef, pid) + \
                 offsetof(PID_t, field))

OFFA(IA);
OFFA(IB);
OFFA(IC);
OFFA(Ialpha);
OFFA(Ibeta);
OFFA(Iq);
OFFA(Id);
OFFA(UA);
OFFA(UB);
OFFA(UC);
OFFA(Ualpha);
OFFA(Ubeta);
OFFA(Uq);
OFFA(Ud);
OFFA(angle);
OFFA(last_angle);
OFFA(angle_el);
OFFA(angle_flange);
OFFA(Velocity);
OFFA(Velocity_flange);
OFFA(Sector);

OFFP(position_pid, KP);
OFFP(position_pid, KI);
OFFP(position_pid, KD);
OFFP(position_pid, error);
OFFP(position_pid, Output);
OFFP(position_pid, last_error);
OFFP(position_pid, last_feedback);
OFFP(velocity_pid, KP);
OFFP(velocity_pid, KI);
OFFP(velocity_pid, KD);
OFFP(velocity_pid, error);
OFFP(velocity_pid, Output);
OFFP(velocity_pid, last_error);
OFFP(velocity_pid, last_feedback);
OFFP(id_pid, KP);
OFFP(id_pid, KI);
OFFP(id_pid, KD);
OFFP(id_pid, error);
OFFP(id_pid, Output);
OFFP(id_pid, last_error);
OFFP(id_pid, last_feedback);
OFFP(iq_pid, KP);
OFFP(iq_pid, KI);
OFFP(iq_pid, KD);
OFFP(iq_pid, error);
OFFP(iq_pid, Output);
OFFP(iq_pid, last_error);
OFFP(iq_pid, last_feedback);

OFFD(Ibus);
OFFD(Ubus);
OFFD(IA_NoOrder);
OFFD(IB_NoOrder);
OFFD(IC_NoOrder);
OFFD(Velocity_raw);
OFFD(angle_all);

OFFC(Vdc);
OFFC(IMAX);
OFFC(UMAX);
OFFC(Ls);
OFFC(Rs);
OFFC(Kt);
OFFC(angle_zero);
OFFC(angle_el_zero);
OFFC(GR);
OFFC(angle_zero_gear_A);
OFFC(angle_zero_gear_B);
OFFC(GT_A);
OFFC(GT_B);
