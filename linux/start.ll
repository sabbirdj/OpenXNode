; What Windows runs first in a program that is built on Linux. It does the part of Microsoft's own start-up code that
; Blood programs need: C's arguments and environment, the runtime's set-up, thread memory, then main.
target datalayout = "e-m:w-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-pc-windows-msvc"

; Functions that have to run before main are listed between these two, by the linker.
@first = internal constant ptr null, section ".CRT$XCA", align 8
@last = internal constant ptr null, section ".CRT$XCZ", align 8

; Each thread gets its own copy of what is between tls_start and tls_end.
@_tls_index = global i32 0, align 4
@tls_start = internal global i64 0, section ".tls", align 8
@tls_end = internal global i64 0, section ".tls$ZZZ", align 8
@no_callbacks = internal constant ptr null, align 8
@_tls_used = constant { ptr, ptr, ptr, ptr, i32, i32 } { ptr @tls_start, ptr @tls_end, ptr @_tls_index, ptr @no_callbacks, i32 0, i32 0 }, section ".rdata$T", align 8

; Settings for Windows' loader: 320 bytes, with DependentLoadFlags at 78. src/pack.blood sets it.
@_load_config_used = constant { i32, [74 x i8], i16, [240 x i8] } { i32 320, [74 x i8] zeroinitializer, i16 2048, [240 x i8] zeroinitializer }, align 8

@_fltused = constant i32 39029 ; says that the program uses floating point

declare void @_initterm(ptr, ptr)
declare void @_set_app_type(i32)
declare i32 @_configure_narrow_argv(i32)
declare i32 @_initialize_narrow_environment()
declare ptr @__p___argc()
declare ptr @__p___argv()
declare ptr @__p__environ()
declare void @exit(i32) noreturn
declare i32 @main(i32, ptr, ptr)

define void @mainCRTStartup() noreturn {
  call void @_set_app_type(i32 2)
  %a = call i32 @_configure_narrow_argv(i32 1)
  %b = call i32 @_initialize_narrow_environment()
  call void @_initterm(ptr @first, ptr @last)
  %argc.at = call ptr @__p___argc()
  %argc = load i32, ptr %argc.at
  %argv.at = call ptr @__p___argv()
  %argv = load ptr, ptr %argv.at
  %env.at = call ptr @__p__environ()
  %env = load ptr, ptr %env.at
  %code = call i32 @main(i32 %argc, ptr %argv, ptr %env)
  call void @exit(i32 %code)
  unreachable
}

; Windows has these two only in a longer form.
declare ptr @__acrt_iob_func(i32)
declare i32 @__stdio_common_vfprintf(i64, ptr, ptr, ptr, ptr)
declare i32 @__stdio_common_vsprintf(i64, ptr, i64, ptr, ptr, ptr)
declare void @llvm.va_start.p0(ptr)

define i32 @printf(ptr %format, ...) {
  %args = alloca ptr, align 8
  call void @llvm.va_start.p0(ptr %args)
  %list = load ptr, ptr %args
  %out = call ptr @__acrt_iob_func(i32 1)
  %n = call i32 @__stdio_common_vfprintf(i64 0, ptr %out, ptr %format, ptr null, ptr %list)
  ret i32 %n
}
define i32 @snprintf(ptr %to, i64 %cap, ptr %format, ...) {
  %args = alloca ptr, align 8
  call void @llvm.va_start.p0(ptr %args)
  %list = load ptr, ptr %args
  %n = call i32 @__stdio_common_vsprintf(i64 2, ptr %to, i64 %cap, ptr %format, ptr null, ptr %list)
  ret i32 %n
}
