package main

import "fmt"

type P struct{ a, b int }

func main() {
	a, b, c := 1, 2, 3
	a, b, c = c, a, b
	fmt.Println(a, b, c)

	var p, q P
	p.a = 1
	q.a = 2
	p, q = q, p
	fmt.Println(p, q)

	x := 5
	px := &x
	y := 7
	*px, y = y, *px
	fmt.Println(x, y)

	i, j := 0, 1
	for k := 0; k < 10; k++ {
		i, j = j, i+j
	}
	fmt.Println(i, j)
}
