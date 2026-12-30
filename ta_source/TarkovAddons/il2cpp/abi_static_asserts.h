#pragma once

#include <cstddef>

#include "libil2cpp/il2cpp-class-internals.h"
#include "libil2cpp/il2cpp-object-internals.h"

// These assertions pin the member order and pointer stride used by the
// project's symbolic IL2CPP readers. Expected offsets are expressed in terms of
// adjacent upstream members, not copied numeric constants.

static_assert(sizeof(Il2CppMethodPointer) == sizeof(void*));
static_assert(sizeof(Il2CppType) == 2 * sizeof(void*));
static_assert(offsetof(Il2CppType, data) == 0);

static_assert(offsetof(Il2CppObject, klass) == 0);
static_assert(offsetof(Il2CppObject, monitor) == offsetof(Il2CppObject, klass) + sizeof(Il2CppObject::klass));

#if IL2CPP_DEBUG
static_assert(offsetof(Il2CppClass, byval_arg) == offsetof(Il2CppClass, debug_name) + sizeof(Il2CppClass::debug_name));
#else
static_assert(offsetof(Il2CppClass, byval_arg) == offsetof(Il2CppClass, namespaze) + sizeof(Il2CppClass::namespaze));
#endif
static_assert(offsetof(Il2CppClass, this_arg) == offsetof(Il2CppClass, byval_arg) + sizeof(Il2CppClass::byval_arg));
static_assert(offsetof(Il2CppClass, klass) == offsetof(Il2CppClass, interopData) + sizeof(Il2CppClass::interopData));
static_assert(offsetof(Il2CppClass, fields) == offsetof(Il2CppClass, klass) + sizeof(Il2CppClass::klass));
static_assert(offsetof(Il2CppClass, methods) == offsetof(Il2CppClass, fields) + sizeof(Il2CppClass::fields));
static_assert(offsetof(Il2CppClass, implementedInterfaces) == offsetof(Il2CppClass, methods) + sizeof(Il2CppClass::methods));
static_assert(offsetof(Il2CppClass, interfaceOffsets) == offsetof(Il2CppClass, implementedInterfaces) + sizeof(Il2CppClass::implementedInterfaces));
static_assert(offsetof(Il2CppClass, static_fields) == offsetof(Il2CppClass, interfaceOffsets) + sizeof(Il2CppClass::interfaceOffsets));
static_assert(offsetof(Il2CppClass, rgctx_data) == offsetof(Il2CppClass, static_fields) + sizeof(Il2CppClass::static_fields));
static_assert(offsetof(Il2CppClass, typeHierarchy) == offsetof(Il2CppClass, rgctx_data) + sizeof(Il2CppClass::rgctx_data));
static_assert(offsetof(Il2CppClass, events) == offsetof(Il2CppClass, typeHierarchy) + sizeof(Il2CppClass::typeHierarchy));
static_assert(offsetof(Il2CppClass, properties) == offsetof(Il2CppClass, events) + sizeof(Il2CppClass::events));
static_assert(offsetof(Il2CppClass, nestedTypes) == offsetof(Il2CppClass, properties) + sizeof(Il2CppClass::properties));
static_assert(offsetof(Il2CppClass, field_count) == offsetof(Il2CppClass, property_count) + sizeof(Il2CppClass::property_count));
static_assert(offsetof(Il2CppClass, event_count) == offsetof(Il2CppClass, field_count) + sizeof(Il2CppClass::field_count));
static_assert(offsetof(Il2CppClass, nested_type_count) == offsetof(Il2CppClass, event_count) + sizeof(Il2CppClass::event_count));

static_assert(offsetof(MethodInfo, methodPointer) == 0);
static_assert(offsetof(MethodInfo, virtualMethodPointer) == offsetof(MethodInfo, methodPointer) + sizeof(MethodInfo::methodPointer));
static_assert(offsetof(MethodInfo, invoker_method) == offsetof(MethodInfo, virtualMethodPointer) + sizeof(MethodInfo::virtualMethodPointer));
static_assert(offsetof(MethodInfo, name) == offsetof(MethodInfo, invoker_method) + sizeof(MethodInfo::invoker_method));
static_assert(offsetof(MethodInfo, klass) == offsetof(MethodInfo, name) + sizeof(MethodInfo::name));
static_assert(offsetof(MethodInfo, return_type) == offsetof(MethodInfo, klass) + sizeof(MethodInfo::klass));
static_assert(offsetof(MethodInfo, parameters) == offsetof(MethodInfo, return_type) + sizeof(MethodInfo::return_type));
static_assert(offsetof(MethodInfo, parameters_count) == offsetof(MethodInfo, slot) + sizeof(MethodInfo::slot));

static_assert(offsetof(FieldInfo, name) == 0);
static_assert(offsetof(FieldInfo, type) == offsetof(FieldInfo, name) + sizeof(FieldInfo::name));
static_assert(offsetof(FieldInfo, parent) == offsetof(FieldInfo, type) + sizeof(FieldInfo::type));
static_assert(offsetof(FieldInfo, offset) == offsetof(FieldInfo, parent) + sizeof(FieldInfo::parent));
static_assert(offsetof(FieldInfo, token) == offsetof(FieldInfo, offset) + sizeof(FieldInfo::offset));

static_assert(offsetof(Il2CppArray, bounds) == sizeof(Il2CppObject));
static_assert(offsetof(Il2CppArray, max_length) == offsetof(Il2CppArray, bounds) + sizeof(Il2CppArray::bounds));
static_assert(offsetof(Il2CppArray, data) == offsetof(Il2CppArray, max_length) + sizeof(Il2CppArray::max_length));
