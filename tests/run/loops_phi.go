package main

import "fmt"

func main() {
	// values carried around loops with break/continue (phi nodes and critical edges)
	a, b := 0, 0
	for i := 0; i < 20; i++ {
		if i%3 == 0 {
			a += i
			continue
		}
		if a > 30 {
			b = a
			break
		}
		b += 1
	}
	fmt.Println(a, b)

	x, y := 1, 2
	for k := 0; k < 5; k++ {
		x, y = y, x
	}
	fmt.Println(x, y)

	n := 0
	for i := 0; i < 4; i++ {
		for j := 0; j < 4; j++ {
			if j > i {
				break
			}
			n++
		}
	}
	fmt.Println(n)
}
