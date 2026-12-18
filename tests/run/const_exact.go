package main

import "fmt"

const Big = 1<<62 + (1<<62 - 1)

func main() {
	// constant expressions are exact: the intermediate 1<<63 does not overflow
	x := 1<<63 - 1
	fmt.Println(x, Big, x == Big)
	fmt.Println(-1<<63, (1<<64)>>2)
}
