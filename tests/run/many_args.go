package main

import "fmt"

type V struct{ x, y int }

func f(a, b, c, d, e, f, g, h, i, j int) int {
	return a - b + c - d + e - f + g - h + i*j
}

func mix(s string, v V, n int, p *V, ok bool, t string, k int) string {
	if ok {
		return s + t
	}
	return t
}

func g7(a, b, c, d, e, f, g int) int {
	return g*1000000 + f*100000 + e*10000 + d*1000 + c*100 + b*10 + a
}

func main() {
	fmt.Println(f(1, 2, 3, 4, 5, 6, 7, 8, 9, 10))
	var v V
	fmt.Println(mix("a", v, 1, &v, true, "b", 2), mix("a", v, 1, nil, false, "c", 3))
	fmt.Println(g7(1, 2, 3, 4, 5, 6, 7))
	fmt.Println(g7(g7(1, 0, 0, 0, 0, 0, 0), 0, 0, 0, 0, 0, 0))
}
