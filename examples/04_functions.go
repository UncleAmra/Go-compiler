package main

import "fmt"

func add(a, b int) int {
	return a + b
}

func gcd(a, b int) int {
	for b != 0 {
		a, b = b, a%b
	}
	return a
}

// More arguments than argument registers: the rest are passed on the stack.
func weighted(a, b, c, d, e, f, g, h int) int {
	return a + 2*b + 3*c + 4*d + 5*e + 6*f + 7*g + 8*h
}

func isEven(n int) bool {
	if n == 0 {
		return true
	}
	return isOdd(n - 1)
}

func isOdd(n int) bool {
	if n == 0 {
		return false
	}
	return isEven(n - 1)
}

func main() {
	fmt.Println(add(20, 22))
	fmt.Println(gcd(1071, 462))
	fmt.Println(weighted(1, 1, 1, 1, 1, 1, 1, 1))
	fmt.Println(isEven(10), isOdd(7), isEven(3))
}
