package main

func fib(n int) int {
    if n < 2 {
        return n
    }
    return fib(n-1) + fib(n-2)
}

func main() int {
    res := fib(10)
    println(res)
    return res
}
