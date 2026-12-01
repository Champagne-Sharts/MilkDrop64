#ifndef MD64_MATHF_H
#define MD64_MATHF_H
/* Self-contained single-precision math, identical on host and N64. */
#define M_PIf 3.14159265358979f
float m_floor(float x);
float m_ceil(float x);
float m_fabs(float x);
float m_sqrt(float x);
float m_sin(float x);
float m_cos(float x);
float m_tan(float x);
float m_atan(float x);
float m_atan2(float y, float x);
float m_asin(float x);
float m_acos(float x);
float m_exp(float x);
float m_log(float x);
float m_pow(float x, float y);
float m_fmod(float x, float y);
#endif
