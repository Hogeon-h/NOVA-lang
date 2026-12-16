#ifndef NOVA_MEM_H
#define NOVA_MEM_H

#include "eval.h"

NovaValue nova_val_none(void);
NovaValue nova_val_bool(int b);
NovaValue nova_val_number(double n);
NovaValue nova_val_string_n(const char* src, int len);
NovaValue nova_val_list_take(NovaList* list);
NovaValue nova_val_func(const NovaStmt* decl, NovaEnv* closure);
NovaValue nova_val_class(NovaClass* cls);
NovaValue nova_val_instance(NovaInstance* inst);
NovaValue nova_val_bound_method(NovaBoundMethod* bm);

NovaValue nova_clone_value(NovaValue src);
void nova_free_value(NovaValue* val);

NovaList* nova_list_new(int initial_capacity);
NovaList* nova_list_retain(NovaList* list);
void nova_list_release(NovaList* list);
int nova_list_append(NovaList* list, NovaValue item);
int nova_list_insert_at(NovaList* list, int idx, NovaValue item);
void nova_list_clear_items(NovaList* list);
int nova_list_detach_for_mutation(NovaList** list_ptr);

NovaEnv* nova_env_new(NovaEnv* parent);
NovaEnv* nova_env_retain(NovaEnv* env);
void nova_env_release(NovaEnv* env);
void nova_env_clear_entries(NovaEnv* env);
int nova_env_find_name(const NovaEnv* env, const char* name, int len);
void nova_env_index_add(NovaEnv* env, int entry_index);

char* nova_dup_n(const char* s, int len);

void nova_func_decl_retain(const NovaStmt* decl);
void nova_func_decl_release(const NovaStmt* decl);

void nova_env_try_break_cycle(NovaEnv* env);

/* dict (dict.c) */
NovaDict* nova_dict_new(void);
NovaDict* nova_dict_retain(NovaDict* d);
void nova_dict_release(NovaDict* d);
void nova_dict_clear(NovaDict* d);
int nova_dict_key_ok(NovaValue k);
int nova_dict_find(const NovaDict* d, NovaValue key);
NovaValue* nova_dict_get(NovaDict* d, NovaValue key);
int nova_dict_set(NovaDict* d, NovaValue key, NovaValue value);
int nova_dict_remove(NovaDict* d, NovaValue key, NovaValue* out);
int nova_dict_detach_for_mutation(NovaDict** dp);
NovaValue nova_val_dict_take(NovaDict* d);

#endif