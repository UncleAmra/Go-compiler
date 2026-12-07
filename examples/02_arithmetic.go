package main

import "fmt"

func main() {
	var a int = 15
	b := 27
	c := a*2 + b - 4
	fmt.Println(c, b, a)

	// Integer division truncates toward zero, % has the sign of the dividend.
	fmt.Println(17/5, 17%5, -17/5, -17%5)

	// Precedence: * binds tighter than +, << is at the level of *.
	fmt.Println(2+3*4, (2+3)*4, 1<<3+1, 1<<(3+1))

	// Bitwise operators.
	x, y := 12, 10
	fmt.Println(x&y, x|y, x^y, ^x, x>>2)

	// Compound assignment and ++/--.
	n := 10
	n += 5
	n -= 3
	n *= 2
	n /= 4
	n %= 4
	n++
	fmt.Println(n)
}
