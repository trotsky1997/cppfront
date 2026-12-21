// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
// Regression tests for cx.cpp2/1 output storage and exception unwinding.
#include "cpp2util.h"
#include <cstdio>
#include <cstdlib>

using cpp2::impl::deferred_init;
using cpp2::impl::out;

static void require(bool ok) {
    if (!ok) {
        std::fputs("unexpected output storage state\n", stderr);
        std::exit(2);
    }
}

struct Value {
    static inline int live = 0;
    static inline int assignments = 0;
    int n;
    explicit Value(int x) : n{x} {
        if (x == -1) {
            throw x;
        }
        ++live;
    }
    Value(Value const&) = delete;
    Value& operator=(Value&& other) {
        ++assignments;
        n = other.n;
        return *this;
    }
    ~Value() { --live; }
};

static void fill(out<Value> parent, bool fail) {
    parent.construct(1);
    Value* address = &parent.value();
    out<Value> child{&parent};
    child.construct(2);
    parent.construct(3);
    require(address == &child.value() && child.value().n == 3 && Value::live == 1);
    if (fail) {
        throw 7;
    }
}

int main(int argc, char**) {
    if (argc > 1) {
        // The default contract exits with failure before dereferencing parent.
        out<Value> bad{static_cast<out<Value>*>(nullptr)};
        return 3;
    }
    {
        deferred_init<Value> storage;
        try {
            out<Value> target{&storage};
            target.construct(-1);
            return 4;
        } catch (int value) {
            require(value == -1 && Value::live == 0);
        }
        try {
            fill(out<Value>{&storage}, true);
            return 5;
        } catch (int value) {
            require(value == 7 && Value::live == 0 && Value::assignments == 2);
        }
        // Fresh after rollback. After success the next call must assign.
        fill(out<Value>{&storage}, false);
        require(storage.value().n == 3 && Value::live == 1 && Value::assignments == 4);
        try {
            fill(out<Value>{&storage}, true);
            return 6;
        } catch (int value) {
            require(value == 7 && storage.value().n == 3);
            require(Value::live == 1 && Value::assignments == 7);
        }
    }
    require(Value::live == 0);
    {
        Value existing{0};
        try {
            fill(out<Value>{&existing}, true);
            return 7;
        } catch (int value) {
            require(value == 7 && existing.n == 3);
            require(Value::live == 1 && Value::assignments == 10);
        }
    }
    require(Value::live == 0);
    return 0;
}
