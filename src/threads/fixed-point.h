#ifndef THREADS_FIXED_POINT_H
#define THREADS_FIXED_POINT_H

#define fp_q 14
#define factor (1 << (fp_q))

typedef int fp17_14;

/* Converts an integer, n, to an fp17_14 */
static inline fp17_14 convert_int_to_fp(int n) 
{
    return n * factor;
}

/* Converts an fp17_14, fp, to an integer (truncated) */
static inline int convert_fp_to_int_truncate (fp17_14 fp)
{
    return fp / factor;
}

/* Converts an fp17_14, fp, to an integer (rounded) */
static inline int convert_fp_to_int_round (fp17_14 fp)
{
    if (fp >= 0)
        return (fp + factor/2) / factor;
    else
        return (fp - factor/2) / factor;
}

/* Adds two fp17_14 */
static inline fp17_14 add_fp_fp (fp17_14 fp1, fp17_14 fp2)
{
    return fp1 + fp2;
}

/* Subtracts fp1 from fp2, both fp17_14 */
static inline fp17_14 sub_fp_from_fp (fp17_14 fp1, fp17_14 fp2)
{
    return fp2 - fp1;   
}

/* Adds integer n to fp17_14 fp */
static inline fp17_14 add_int_fp (fp17_14 fp, int n)
{
    return fp + (n * factor);
}

/* Subtracts integer n from fp17_14 fp */
static inline fp17_14 sub_int_from_fp (fp17_14 fp, int n)
{
    return fp - n * factor;
}

/* Multiply two fp17_14 numbers */
static inline fp17_14 mult_fp_fp (fp17_14 fp1, fp17_14 fp2)
{
    return ((int64_t) fp1) * fp2 / factor;
}

/* Multiply integer n with fp17_14 fp */
static inline fp17_14 mult_fp_int (fp17_14 fp, int n)
{
    return fp * n;
}

/* Divides fp1 by fp2, both fp17_14 */
static inline fp17_14 div_fp_by_fp (fp17_14 fp1, fp17_14 fp2)
{
    return ((int64_t) fp1) * factor / fp2;
}

/* Divides fp1 by integer n */
static inline fp17_14 div_fp_by_int (fp17_14 fp, int n)
{
    return fp / n;
}

#endif