#pragma once

// Shared source corpus: both the real Native build and runtime replacement use
// these exact bytes, so the test cannot substitute a mock Native entry.
inline constexpr const char* hybridFixtureSource = R"arp(var calls: int = 0
var saved: any = nil

def save_generator(n: int):
    saved = values(n)

def a(x: int) -> int:
    return b(x)
def b(x: int) -> int:
    return c(x) + 1
def c(x: int) -> int:
    calls = calls + 1
    return x * 2
def read_calls() -> int:
    return calls
def make_counter(start: int) -> () -> int:
    var count: int = start
    def inc() -> int:
        count = count + 1
        return count
    return inc
def invoke_callback(callback: () -> int) -> int:
    return callback()
def values(value: int) -> int:
    yield value
    return value + 1

def callback_values(gate: any) -> int:
    var first: int = await gate
    yield first
    var second: int = await gate
    return second

def retained_values(value: any):
    yield value

def retained_closure(value: any) -> () -> any:
    def read() -> any:
        return value
    return read
def wait(gate: any) -> int:
    var ready: int = await gate
    return ready + 1
def make_waiter() -> (any) -> int:
    def waiter(gate: any) -> int:
        var ready: int = await gate
        return ready + 1
    return waiter

def invoke_waiter(callback: (any) -> int, gate: any) -> int:
    return callback(gate) + 2

def recurse(n: int) -> int:
    if n == 0:
        return 0
    return recurse(n - 1) + 1
class Counter:
    value: int
    def __init__(self, start: int):
        self.value = start
    def next(self) -> int:
        self.value = self.value + 1
        return self.value
def divide(x: int) -> int:
    return 12 / x

def middle(x: int) -> int:
    return divide(x)

def handled(x: int) -> int:
    try:
        return middle(x)
    except as error:
        return 91
    return 0

def work(n: int) -> int:
    var result: int = 0
    for i in range(n):
        result = result + c(i)
    return result

def make_method(start: int) -> () -> int:
    var counter: Counter = Counter(start)
    return counter.next
)arp";

// Cross-module source uses explicit ScriptFunctionContract imports.
inline constexpr const char* hybridCallerSource = R"arp(from hybrid import a, wait, values
import hybrid

def outer(x: int) -> int:
    return a(x) + 100

def qualified_outer(x: int) -> int:
    return hybrid.a(x) + 200

def chain(gate: any) -> int:
    return wait(gate) + 100

def make_values(x: int) -> any:
    return values(x)
)arp";
