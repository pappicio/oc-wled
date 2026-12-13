#ifndef OCWLED_JSON_H
#define OCWLED_JSON_H
#include <stddef.h>
typedef enum { J_NULL=0,J_OBJECT,J_ARRAY,J_STRING,J_PRIMITIVE } JType;
typedef struct { JType type; int start,end,size,next,parent; } JToken;
typedef struct { const char *src; JToken *tokens; int count,capacity,pos; } JDoc;
int j_parse(JDoc *d,const char *src);
void j_free(JDoc *d);
int j_get(const JDoc *d,int object,const char *key);
int j_at(const JDoc *d,int array,int index);
int j_root(const JDoc *d);
int j_string(const JDoc *d,int token,char *out,size_t cap);
double j_number(const JDoc *d,int token,double fallback);
int j_bool(const JDoc *d,int token,int fallback);
int j_is_null(const JDoc *d,int token);
#endif
